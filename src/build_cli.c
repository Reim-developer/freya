#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "cli_internal.h"
#include "freya/build_graph.h"
#include "freya/cpp_codegen.h"

/* The freya build command: generates the C++ project form
   (default) or the explicit single-file form from the
   intermediate build graph. Backend, profile, output, and
   configure/build steps are all explicit options; nothing
   is inferred from the environment and no build system runs
   unless --configure or --build asks for it. */

static char *default_cpp_output(const char *path) {
    size_t length = strlen(path);
    char *output;
    if (length > 5 && strcmp(path + length - 5, ".frey") == 0) {
        /* ".frey" (5) becomes ".cpp" (4) plus the NUL: the
           allocation is the full path length. */
        output = (char *)malloc(length);
        if (output == NULL) return NULL;
        memcpy(output, path, length - 5);
        memcpy(output + length - 5, ".cpp", 5);
        return output;
    }
    output = (char *)malloc(length + 5);
    if (output == NULL) return NULL;
    memcpy(output, path, length);
    memcpy(output + length, ".cpp", 5);
    return output;
}

/* The support archive path beside a generated file: the
   output directory (when the output path names one) plus the
   platform archive file name. A generated program that
   reaches std/crypto hashes, std/tcp, or std/https links
   this sibling archive; no distribution path is involved. */
static char *support_bundle_path(const char *output_path) {
    const char *filename = freya_cpp_support_bundle_filename();
    const char *slash = strrchr(output_path, '/');
    const char *backslash = strrchr(output_path, '\\');
    const char *separator = slash;
    char *path;
    size_t directory_length;
    if (backslash != NULL &&
        (separator == NULL || backslash > separator)) {
        separator = backslash;
    }
    directory_length =
        separator == NULL
            ? 0
            : (size_t)(separator - output_path) + 1;
    path = (char *)malloc(directory_length + strlen(filename) +
                          1);
    if (path == NULL) return NULL;
    memcpy(path, output_path, directory_length);
    memcpy(path + directory_length, filename,
           strlen(filename) + 1);
    return path;
}

/* Path equality for the output/archive collision check.
   Windows file names are case-insensitive, so the comparison
   is too; elsewhere it is exact. */
static int same_path(const char *left, const char *right) {
#if defined(_WIN32)
    return _stricmp(left, right) == 0;
#else
    return strcmp(left, right) == 0;
#endif
}

static int write_text_file(const char *path, const char *text) {
    FILE *out = fopen(path, "wb");
    size_t length = strlen(text);
    if (out == NULL) return 0;
    if (fwrite(text, 1, length, out) != length) {
        fclose(out);
        return 0;
    }
    return fclose(out) == 0;
}

/* A generated file's modification time, captured before a
   rewrite so the new stamp never moves backwards. */
typedef struct {
    int present;
    long long seconds;
    long nanoseconds;
} GeneratedStamp;

static GeneratedStamp capture_generated_stamp(
    const char *path) {
    GeneratedStamp stamp;
    stamp.present = 0;
    stamp.seconds = 0;
    stamp.nanoseconds = 0;
#if defined(_WIN32)
    {
        HANDLE handle = CreateFileA(
            path, FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE |
                FILE_SHARE_DELETE,
            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        FILETIME written;
        ULARGE_INTEGER value;
        if (handle == INVALID_HANDLE_VALUE) return stamp;
        if (GetFileTime(handle, NULL, NULL, &written)) {
            value.LowPart = written.dwLowDateTime;
            value.HighPart = written.dwHighDateTime;
            /* FILETIME counts 100-nanosecond intervals
               since 1601; convert to Unix seconds. */
            stamp.seconds =
                (long long)(value.QuadPart / 10000000ULL) -
                11644473600LL;
            stamp.nanoseconds =
                (long)(value.QuadPart % 10000000ULL) * 100L;
            stamp.present = 1;
        }
        CloseHandle(handle);
    }
#else
    {
        struct stat info;
        if (stat(path, &info) == 0) {
            /* Whole seconds: generated stamps are whole
               seconds, and the sub-second stat fields are
               not portable across POSIX platforms. */
            stamp.seconds = (long long)info.st_mtime;
            stamp.present = 1;
        }
    }
#endif
    return stamp;
}

/* Stamps a just-written generated file at the next whole
   second, or at its previous stamp when that is later:
   a changed file's timestamp never moves backwards, so it
   cannot compare older than artifacts built from its
   previous content after an earlier future stamp or a
   clock step. Build tools that compare timestamps at
   second granularity (the macOS make) otherwise see a file
   regenerated in the same second as the object and
   executable built from its previous content as unchanged.
   The stamp is newer than every artifact built before this
   generation, so the recompile triggers; the relink
   triggers because the generated link and archive rules
   depend on the generated sources themselves (see the
   CMake renderer), not only on the recompiled object,
   which can finish in the previous executable's second.
   Unchanged files are never stamped: a no-op regeneration
   leaves every timestamp untouched. */
static int stamp_generated_file(const char *path,
                                GeneratedStamp previous) {
    long long seconds;
    long nanoseconds = 0;
#if defined(_WIN32)
    FILETIME now;
    ULARGE_INTEGER value;
    HANDLE handle;
    BOOL ok;
    GetSystemTimeAsFileTime(&now);
    value.LowPart = now.dwLowDateTime;
    value.HighPart = now.dwHighDateTime;
    seconds = (long long)(value.QuadPart / 10000000ULL) -
              11644473600LL + 1;
    if (previous.present &&
        (previous.seconds > seconds ||
         (previous.seconds == seconds &&
          previous.nanoseconds > 0))) {
        seconds = previous.seconds;
        nanoseconds = previous.nanoseconds;
    }
    value.QuadPart =
        (unsigned long long)(seconds + 11644473600LL) *
            10000000ULL +
        (unsigned long long)(nanoseconds / 100);
    now.dwLowDateTime = value.LowPart;
    now.dwHighDateTime = value.HighPart;
    handle = CreateFileA(path, FILE_WRITE_ATTRIBUTES,
                         FILE_SHARE_READ | FILE_SHARE_WRITE |
                             FILE_SHARE_DELETE,
                         NULL, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL, NULL);
    if (handle == INVALID_HANDLE_VALUE) return 0;
    ok = SetFileTime(handle, NULL, NULL, &now);
    CloseHandle(handle);
    return ok != 0;
#else
    struct timespec times[2];
    if (clock_gettime(CLOCK_REALTIME, &times[0]) != 0) {
        return 0;
    }
    seconds = (long long)times[0].tv_sec + 1;
    if (previous.present &&
        (previous.seconds > seconds ||
         (previous.seconds == seconds &&
          previous.nanoseconds > 0))) {
        seconds = previous.seconds;
        nanoseconds = previous.nanoseconds;
    }
    times[1].tv_sec = (time_t)seconds;
    times[1].tv_nsec = nanoseconds;
    return utimensat(AT_FDCWD, path, times, 0) == 0;
#endif
}

/* Writes text only when the file content differs, so
   regenerating a project after touching one module leaves
   every other file's timestamp untouched and the build
   system recompiles only that module's translation unit.
   Returns 1 on success (written or already identical). */
static int write_text_file_if_changed(const char *path,
                                      const char *text) {
    size_t length = strlen(text);
    GeneratedStamp previous = capture_generated_stamp(path);
    FILE *in = fopen(path, "rb");
    if (in != NULL) {
        char *existing = (char *)malloc(length + 1);
        size_t read;
        int identical = 0;
        if (existing != NULL) {
            read = fread(existing, 1, length + 1, in);
            identical = read == length &&
                        memcmp(existing, text, length) == 0;
            free(existing);
        }
        fclose(in);
        if (identical) return 1;
    }
    return write_text_file(path, text) &&
           stamp_generated_file(path, previous);
}

/* The support archive, written only when its bytes differ,
   for the same incremental reason as the text files. */
static int write_support_bundle_if_changed(const char *path) {
    GeneratedStamp previous = capture_generated_stamp(path);
    size_t length = freya_cpp_support_bundle_length();
    unsigned char *bytes =
        (unsigned char *)malloc(length == 0 ? 1 : length);
    FILE *in;
    int identical = 0;
    if (bytes == NULL) return 0;
    if (!freya_cpp_support_bundle_copy(bytes, length)) {
        free(bytes);
        return 0;
    }
    in = fopen(path, "rb");
    if (in != NULL) {
        unsigned char *existing =
            (unsigned char *)malloc(length + 1);
        if (existing != NULL) {
            size_t read = fread(existing, 1, length + 1, in);
            identical = read == length &&
                        memcmp(existing, bytes, length) == 0;
            free(existing);
        }
        fclose(in);
    }
    free(bytes);
    if (identical) return 1;
    return freya_cpp_support_bundle_write(path) &&
           stamp_generated_file(path, previous);
}

static int make_directory(const char *path) {
#if defined(_WIN32)
    return _mkdir(path) == 0 || errno == EEXIST;
#else
    return mkdir(path, 0777) == 0 || errno == EEXIST;
#endif
}

/* Creates every directory on the way to a file path
   (project root, then src/). */
static int make_parent_directories(const char *path) {
    char *copy = (char *)malloc(strlen(path) + 1);
    char *at;
    int ok = 1;
    if (copy == NULL) return 0;
    strcpy(copy, path);
    for (at = copy + 1; *at != '\0'; at++) {
        if (*at == '/' || *at == '\\') {
            *at = '\0';
            if (!make_directory(copy)) ok = 0;
            *at = '/';
        }
    }
    free(copy);
    return ok;
}

static char *join_path(const char *directory, const char *name) {
    size_t directory_length = strlen(directory);
    size_t name_length = strlen(name);
    int separator = directory_length > 0 &&
                    directory[directory_length - 1] != '/' &&
                    directory[directory_length - 1] != '\\';
    char *path = (char *)malloc(directory_length + name_length +
                                (separator ? 2 : 1));
    if (path == NULL) return NULL;
    memcpy(path, directory, directory_length);
    if (separator) path[directory_length++] = '/';
    memcpy(path + directory_length, name, name_length + 1);
    return path;
}

/* The default project directory: "<stem>-cpp" beside the
   entry file. */
static char *default_project_dir(const char *path) {
    const char *slash = strrchr(path, '/');
    const char *backslash = strrchr(path, '\\');
    const char *separator = slash;
    const char *base;
    size_t stem_length;
    char *dir;
    if (backslash != NULL &&
        (separator == NULL || backslash > separator)) {
        separator = backslash;
    }
    base = separator == NULL ? path : separator + 1;
    stem_length = strlen(base);
    if (stem_length > 5 &&
        strcmp(base + stem_length - 5, ".frey") == 0) {
        stem_length -= 5;
    }
    dir = (char *)malloc((size_t)(base - path) + stem_length +
                         5);
    if (dir == NULL) return NULL;
    memcpy(dir, path, (size_t)(base - path));
    memcpy(dir + (base - path), base, stem_length);
    memcpy(dir + (base - path) + stem_length, "-cpp", 5);
    return dir;
}

/* Runs one external command with an explicit argv, no
   shell, inheriting the terminal. Returns its exit status,
   or 2 when it cannot start. Only ever called for the
   explicit --configure and --build flags: generating a
   project never runs a build system implicitly. */
static int run_external(char *const argv[]) {
#if defined(_WIN32)
    intptr_t status = _spawnvp(_P_WAIT, argv[0],
                               (const char *const *)argv);
    if (status == -1) {
        fprintf(stderr, "freya: cannot run '%s'\n", argv[0]);
        return 2;
    }
    return (int)status;
#else
    pid_t pid = fork();
    int status;
    if (pid < 0) {
        fprintf(stderr, "freya: cannot run '%s'\n", argv[0]);
        return 2;
    }
    if (pid == 0) {
        execvp(argv[0], argv);
        _exit(127);
    }
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return 2;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return 2;
#endif
}

typedef struct {
    const char *target;
    const char *path;
    const char *output_path; /* -o, single-file only */
    const char *out_dir;
    const char *project_name;
    const char *generator;
    FreyaBuildBackend backend;
    FreyaBuildProfile profile;
    int single_file;
    int configure;
    int build;
} BuildOptions;

static int build_single_file(const BuildOptions *options) {
    const char *path = options->path;
    const char *output_path = options->output_path;
    char *owned_output = NULL;
    FreyaArena *arena = NULL;
    FreyaProgram program;
    FreyaDiagList diags;
    FreyaCppOutput generated;
    GeneratedStamp previous_output;
    int status;
    if (output_path == NULL) {
        owned_output = default_cpp_output(path);
        if (owned_output == NULL) {
            fputs("freya: out of memory\n", stderr);
            return 2;
        }
        output_path = owned_output;
    }
    status = freya_cli_load_program(path, &arena, &program);
    if (status != 0) {
        free(owned_output);
        return status;
    }
    freya_diag_init(&diags);
    if (!freya_generate_cpp_output(arena, &program, path,
                                   &diags, &generated)) {
        freya_diag_print(&diags, path, stderr);
        freya_arena_free(arena);
        free(owned_output);
        return 1;
    }
    /* A program reaching the support primitives gets the
       bundled archive beside the generated file, written
       first so a failed archive write leaves no generated
       file claiming a sibling that is not there. The output
       path itself must not be the archive path: the two
       writes would destroy each other. */
    previous_output = capture_generated_stamp(output_path);
    if (generated.uses_support_bundle) {
        char *bundle_path = support_bundle_path(output_path);
        GeneratedStamp previous_bundle;
        if (bundle_path == NULL) {
            fputs("freya: out of memory\n", stderr);
            free(generated.source);
            freya_arena_free(arena);
            free(owned_output);
            return 2;
        }
        if (same_path(bundle_path, output_path)) {
            fprintf(stderr,
                    "freya: output '%s' is the support "
                    "archive path; choose another -o path\n",
                    output_path);
            free(bundle_path);
            free(generated.source);
            freya_arena_free(arena);
            free(owned_output);
            return 2;
        }
        previous_bundle =
            capture_generated_stamp(bundle_path);
        if (!freya_cpp_support_bundle_write(bundle_path) ||
            !stamp_generated_file(bundle_path,
                                  previous_bundle)) {
            fprintf(stderr, "freya: cannot write '%s'\n",
                    bundle_path);
            free(bundle_path);
            free(generated.source);
            freya_arena_free(arena);
            free(owned_output);
            return 2;
        }
        free(bundle_path);
    }
    if (!write_text_file(output_path, generated.source) ||
        !stamp_generated_file(output_path, previous_output)) {
        fprintf(stderr, "freya: cannot write '%s'\n",
                output_path);
        free(generated.source);
        freya_arena_free(arena);
        free(owned_output);
        return 2;
    }
    free(generated.source);
    freya_arena_free(arena);
    free(owned_output);
    return 0;
}

static int build_project(const BuildOptions *options) {
    const char *path = options->path;
    char *owned_dir = NULL;
    const char *out_dir = options->out_dir;
    FreyaArena *arena = NULL;
    FreyaProgram program;
    FreyaDiagList diags;
    FreyaCppProject project;
    FreyaCppProjectOptions project_options;
    int status;
    size_t i;
    if (out_dir == NULL) {
        owned_dir = default_project_dir(path);
        if (owned_dir == NULL) {
            fputs("freya: out of memory\n", stderr);
            return 2;
        }
        out_dir = owned_dir;
    }
    status = freya_cli_load_program(path, &arena, &program);
    if (status != 0) {
        free(owned_dir);
        return status;
    }
    project_options.backend = options->backend;
    project_options.profile = options->profile;
    project_options.project_name = options->project_name;
    project_options.kind = FREYA_CPP_PROJECT_BINARY;
    freya_diag_init(&diags);
    if (!freya_generate_cpp_project(arena, &program, path,
                                    project_options, &diags,
                                    &project)) {
        freya_diag_print(&diags, path, stderr);
        freya_arena_free(arena);
        free(owned_dir);
        return 1;
    }
    for (i = 0; i < project.file_count; i++) {
        char *file_path =
            join_path(out_dir, project.files[i].path);
        if (file_path == NULL) {
            fputs("freya: out of memory\n", stderr);
            freya_cpp_project_free(&project);
            freya_arena_free(arena);
            free(owned_dir);
            return 2;
        }
        if (!make_parent_directories(file_path) ||
            !write_text_file_if_changed(
                file_path, project.files[i].content)) {
            fprintf(stderr, "freya: cannot write '%s'\n",
                    file_path);
            free(file_path);
            freya_cpp_project_free(&project);
            freya_arena_free(arena);
            free(owned_dir);
            return 2;
        }
        free(file_path);
    }
    if (project.uses_support_bundle) {
        /* The archive location comes from the graph's
           imported target, per platform family. */
        const FreyaBuildTarget *support = freya_build_graph_find(
            &project.graph, "freya_cpp_support");
        const char *location = NULL;
        char *archive_path;
        if (support != NULL) {
#if defined(_WIN32)
            location = support->imported_location_windows;
#else
            location = support->imported_location;
#endif
        }
        archive_path =
            location == NULL ? NULL
                             : join_path(out_dir, location);
        if (archive_path == NULL ||
            !write_support_bundle_if_changed(archive_path)) {
            fprintf(stderr, "freya: cannot write '%s'\n",
                    archive_path == NULL ? out_dir
                                         : archive_path);
            free(archive_path);
            freya_cpp_project_free(&project);
            freya_arena_free(arena);
            free(owned_dir);
            return 2;
        }
        free(archive_path);
    }
    printf("wrote %s (%s backend, %s profile)\n", out_dir,
           options->backend == FREYA_BUILD_BACKEND_BAZEL
               ? "bazel"
               : "cmake",
           options->profile == FREYA_BUILD_PROFILE_DEBUG
               ? "debug"
               : "release");
    freya_cpp_project_free(&project);
    freya_arena_free(arena);
    if (options->configure || options->build) {
        char *build_dir = join_path(out_dir, "build");
        char *build_type = (char *)(options->profile ==
                                            FREYA_BUILD_PROFILE_DEBUG
                                        ? "-DCMAKE_BUILD_TYPE=Debug"
                                        : "-DCMAKE_BUILD_TYPE=Release");
        char *config = (char *)(options->profile ==
                                        FREYA_BUILD_PROFILE_DEBUG
                                    ? "Debug"
                                    : "Release");
        char *configure_argv[9];
        int at = 0;
        if (build_dir == NULL) {
            fputs("freya: out of memory\n", stderr);
            free(owned_dir);
            return 2;
        }
        configure_argv[at++] = (char *)"cmake";
        configure_argv[at++] = (char *)"-S";
        configure_argv[at++] = (char *)out_dir;
        configure_argv[at++] = (char *)"-B";
        configure_argv[at++] = build_dir;
        if (options->generator != NULL) {
            configure_argv[at++] = (char *)"-G";
            configure_argv[at++] = (char *)options->generator;
        }
        configure_argv[at++] = build_type;
        configure_argv[at] = NULL;
        status = run_external(configure_argv);
        if (status == 0 && options->build) {
            char *build_argv[] = {(char *)"cmake",
                                  (char *)"--build", build_dir,
                                  (char *)"--config", config,
                                  NULL};
            status = run_external(build_argv);
        }
        free(build_dir);
        free(owned_dir);
        return status == 0 ? 0 : 2;
    }
    free(owned_dir);
    return 0;
}

int freya_build_command(int argc, char **argv) {
    BuildOptions options;
    int i;
    memset(&options, 0, sizeof options);
    options.backend = FREYA_BUILD_BACKEND_CMAKE;
    options.profile = FREYA_BUILD_PROFILE_RELEASE;
    for (i = 2; i < argc; i++) {
        const char *arg = argv[i];
        const char *value = NULL;
        /* Options taking a value, as "--name value" or
           "--name=value". */
        static const char *const value_options[] = {
            "--target", "--backend", "--out-dir",
            "--profile", "--name",   "--generator",
        };
        size_t v;
        int matched = 0;
        for (v = 0; v < sizeof value_options /
                            sizeof value_options[0];
             v++) {
            size_t length = strlen(value_options[v]);
            if (strcmp(arg, value_options[v]) == 0) {
                if (i + 1 >= argc) {
                    fprintf(stderr,
                            "freya build: %s expects a "
                            "value\n",
                            arg);
                    freya_cli_print_usage(stderr);
                    return 2;
                }
                value = argv[++i];
                matched = 1;
            } else if (strncmp(arg, value_options[v],
                               length) == 0 &&
                       arg[length] == '=') {
                value = arg + length + 1;
                matched = 1;
            }
            if (matched) {
                if (v == 0) {
                    options.target = value;
                } else if (v == 1) {
                    if (strcmp(value, "cmake") == 0) {
                        options.backend =
                            FREYA_BUILD_BACKEND_CMAKE;
                    } else if (strcmp(value, "bazel") == 0) {
                        options.backend =
                            FREYA_BUILD_BACKEND_BAZEL;
                    } else if (strcmp(value, "native") == 0) {
                        options.backend =
                            FREYA_BUILD_BACKEND_NATIVE;
                    } else {
                        fprintf(stderr,
                                "freya build: unsupported "
                                "backend '%s'; supported "
                                "backends are 'cmake' and "
                                "'bazel'\n",
                                value);
                        return 2;
                    }
                } else if (v == 2) {
                    options.out_dir = value;
                } else if (v == 3) {
                    if (strcmp(value, "debug") == 0) {
                        options.profile =
                            FREYA_BUILD_PROFILE_DEBUG;
                    } else if (strcmp(value, "release") == 0) {
                        options.profile =
                            FREYA_BUILD_PROFILE_RELEASE;
                    } else {
                        fprintf(stderr,
                                "freya build: unsupported "
                                "profile '%s'; supported "
                                "profiles are 'debug' and "
                                "'release'\n",
                                value);
                        return 2;
                    }
                } else if (v == 4) {
                    options.project_name = value;
                } else {
                    options.generator = value;
                }
                break;
            }
        }
        if (matched) continue;
        if (strcmp(arg, "-o") == 0) {
            if (i + 1 >= argc) {
                fputs("freya build: -o expects a value\n",
                      stderr);
                freya_cli_print_usage(stderr);
                return 2;
            }
            options.output_path = argv[++i];
        } else if (strcmp(arg, "--single-file") == 0) {
            options.single_file = 1;
        } else if (strcmp(arg, "--configure") == 0) {
            options.configure = 1;
        } else if (strcmp(arg, "--build") == 0) {
            options.build = 1;
        } else if (arg[0] == '-' && arg[1] != '\0') {
            fprintf(stderr, "freya build: unknown option '%s'\n",
                    arg);
            freya_cli_print_usage(stderr);
            return 2;
        } else if (options.path != NULL) {
            fputs("freya build: exactly one input file is "
                  "expected\n",
                  stderr);
            freya_cli_print_usage(stderr);
            return 2;
        } else {
            options.path = arg;
        }
    }
    if (options.target == NULL || options.path == NULL) {
        fputs("freya build: --target and an input file are "
              "required\n",
              stderr);
        freya_cli_print_usage(stderr);
        return 2;
    }
    if (strcmp(options.target, "cpp") != 0) {
        fprintf(stderr,
                "freya build: unsupported target '%s'; the "
                "supported target is 'cpp'\n",
                options.target);
        return 2;
    }
    if (options.backend == FREYA_BUILD_BACKEND_NATIVE) {
        fputs("freya build: the native backend is not "
              "available yet; select --backend cmake or "
              "--backend bazel explicitly\n",
              stderr);
        return 2;
    }
    if (options.single_file) {
        if (options.out_dir != NULL ||
            options.project_name != NULL ||
            options.configure || options.build ||
            options.generator != NULL ||
            options.backend != FREYA_BUILD_BACKEND_CMAKE) {
            fputs("freya build: --single-file takes only -o; "
                  "project options (--backend, --out-dir, "
                  "--name, --configure, --build, "
                  "--generator) need the project form\n",
                  stderr);
            return 2;
        }
        return build_single_file(&options);
    }
    if (options.output_path != NULL) {
        fputs("freya build: -o names the single-file output "
              "and needs --single-file; the project form "
              "takes --out-dir\n",
              stderr);
        return 2;
    }
    if (options.generator != NULL && !options.configure &&
        !options.build) {
        fputs("freya build: --generator only applies with "
              "--configure or --build\n",
              stderr);
        return 2;
    }
    if ((options.configure || options.build) &&
        options.backend != FREYA_BUILD_BACKEND_CMAKE) {
        fputs("freya build: --configure and --build run "
              "CMake and need --backend cmake\n",
              stderr);
        return 2;
    }
    return build_project(&options);
}

