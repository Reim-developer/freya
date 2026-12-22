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
#include "freya/build_file.h"
#include "freya/build_graph.h"
#include "freya/cpp_codegen.h"

/* The freya build command, in two explicit forms.
 *
 * The build.frey form (freya build [target]) analyzes the
 * declared graph in the sandbox and builds it with the
 * selected backend: CMake and Bazel render the merged
 * intermediate graph and run only under --configure or
 * --build; the native backend executes the action graph
 * with the Freya executor. The C++ form
 * (freya build --target cpp <file.frey>) generates one
 * entry module's project, or executes it natively when
 * the native backend is selected without --generate-only.
 * Backend, profile, output, toolchain, and jobs are all
 * explicit options; nothing is inferred from the
 * environment. */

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
    fflush(stdout);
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

/* run_external in one working directory (the generated
   Bazel workspace). Restores the caller's directory. */
static int run_external_in(char *const argv[],
                           const char *directory) {
    char cwd[4096];
    int status;
#if defined(_WIN32)
    if (_getcwd(cwd, sizeof cwd) == NULL ||
        _chdir(directory) != 0) {
        fprintf(stderr, "freya: cannot enter '%s'\n", directory);
        return 2;
    }
    status = run_external(argv);
    if (_chdir(cwd) != 0) return 2;
#else
    if (getcwd(cwd, sizeof cwd) == NULL ||
        chdir(directory) != 0) {
        fprintf(stderr, "freya: cannot enter '%s'\n", directory);
        return 2;
    }
    status = run_external(argv);
    if (chdir(cwd) != 0) return 2;
#endif
    return status;
}

typedef struct {
    const char *target;
    const char *path;
    const char *output_path; /* -o, single-file only */
    const char *out_dir;
    const char *project_name;
    const char *generator;
    const char *file;     /* --file, build.frey form */
    const char *selected; /* positional target, build.frey form */
    const char *kind;     /* --kind, C++ form */
    const char *toolchain;
    const char *cxx;
    const char *ar;
    const char *target_triple;
    const char *sysroot;
    const char *freya_executable;
    FreyaBuildBackend backend;
    FreyaBuildProfile profile;
    int backend_set;
    int profile_set;
    int jobs;
    int single_file;
    int configure;
    int build;
    int explain;
    int generate_only;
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
    status = freya_cli_load_program_with_main(
        path,
        !(options->kind != NULL &&
          strcmp(options->kind, "library") == 0),
        &arena, &program);
    if (status != 0) {
        free(owned_dir);
        return status;
    }
    project_options.backend = options->backend;
    project_options.profile = options->profile;
    project_options.project_name = options->project_name;
    project_options.kind =
        options->kind != NULL &&
                strcmp(options->kind, "library") == 0
            ? FREYA_CPP_PROJECT_LIBRARY
            : FREYA_CPP_PROJECT_BINARY;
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
               : options->backend == FREYA_BUILD_BACKEND_NATIVE
                     ? "native"
                     : "cmake",
           options->profile == FREYA_BUILD_PROFILE_DEBUG
               ? "debug"
               : "release");
    freya_cpp_project_free(&project);
    freya_arena_free(arena);
    if (options->build &&
        options->backend == FREYA_BUILD_BACKEND_BAZEL) {
        char *build_argv[] = {(char *)"bazel", (char *)"build",
                              (char *)"//...", NULL};
        status = run_external_in(build_argv, out_dir);
        free(owned_dir);
        return status == 0 ? 0 : 2;
    }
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

static char *copy_cli_string(const char *text) {
    char *copy = (char *)malloc(strlen(text) + 1);
    if (copy == NULL) {
        fputs("freya: out of memory\n", stderr);
        exit(2);
    }
    strcpy(copy, text);
    return copy;
}

static char *copy_cli_range(const char *text, size_t length) {
    char *copy = (char *)malloc(length + 1);
    if (copy == NULL) {
        fputs("freya: out of memory\n", stderr);
        exit(2);
    }
    memcpy(copy, text, length);
    copy[length] = '\0';
    return copy;
}

/* Lexical absolute path for relative-prefix computation:
   joins the working directory and cancels "." and ".."
   components without touching the filesystem. */
static char *absolute_cli_path(const char *path) {
    char cwd[4096];
    char *joined;
    char *copy;
    char *parts[512];
    size_t count = 0;
    char *cursor;
    char *result;
    size_t length = 2;
    size_t i;
    int windows_drive = 0;
    if (path[0] == '/' || path[0] == '\\' ||
        (path[0] != '\0' && path[1] == ':')) {
        joined = copy_cli_string(path);
    } else {
#if defined(_WIN32)
        if (_getcwd(cwd, sizeof cwd) == NULL) {
            return copy_cli_string(path);
        }
#else
        if (getcwd(cwd, sizeof cwd) == NULL) {
            return copy_cli_string(path);
        }
#endif
        joined = join_path(cwd, path);
        if (joined == NULL) {
            fputs("freya: out of memory\n", stderr);
            exit(2);
        }
    }
    copy = joined;
    if (copy[0] != '\0' && copy[1] == ':') {
        windows_drive = 1;
        cursor = copy + 2;
    } else {
        cursor = copy;
    }
    while (*cursor != '\0' && count < 512) {
        char *slash = cursor;
        while (*slash != '\0' && *slash != '/' &&
               *slash != '\\') {
            slash++;
        }
        if (slash > cursor) {
            size_t part_length = (size_t)(slash - cursor);
            if (part_length == 1 && cursor[0] == '.') {
                /* Drop. */
            } else if (part_length == 2 && cursor[0] == '.' &&
                       cursor[1] == '.') {
                if (count > 0) count--;
            } else {
                parts[count++] =
                    copy_cli_range(cursor, part_length);
            }
        }
        cursor = *slash == '\0' ? slash : slash + 1;
    }
    for (i = 0; i < count; i++) length += strlen(parts[i]) + 1;
    result = (char *)malloc(length + 3);
    if (result == NULL) {
        fputs("freya: out of memory\n", stderr);
        exit(2);
    }
    result[0] = '\0';
    if (windows_drive) {
        result[0] = copy[0];
        result[1] = ':';
        result[2] = '\0';
    }
    for (i = 0; i < count; i++) {
        strcat(result, "/");
        strcat(result, parts[i]);
        free(parts[i]);
    }
    if (result[0] == '\0') strcpy(result, "/");
    free(joined);
    return result;
}

/* Relative path from one directory to another, with a
   trailing slash, or "" when they coincide. NULL when no
   relative path exists (different Windows drives). */
static char *relative_prefix(const char *from_dir,
                             const char *to_dir) {
    char *from_abs = absolute_cli_path(from_dir);
    char *to_abs = absolute_cli_path(to_dir);
    char *from_parts[512];
    char *to_parts[512];
    size_t from_count = 0;
    size_t to_count = 0;
    size_t common = 0;
    size_t i;
    char *result;
    size_t length = 1;
    char *cursor;
    if ((from_abs[1] == ':') != (to_abs[1] == ':') ||
        (from_abs[1] == ':' &&
         from_abs[0] != to_abs[0])) {
        free(from_abs);
        free(to_abs);
        return NULL;
    }
    cursor = from_abs[1] == ':' ? from_abs + 2 : from_abs;
    while (*cursor != '\0' && from_count < 512) {
        char *slash = cursor;
        while (*slash != '\0' && *slash != '/') slash++;
        if (slash > cursor) {
            from_parts[from_count++] = copy_cli_range(
                cursor, (size_t)(slash - cursor));
        }
        cursor = *slash == '\0' ? slash : slash + 1;
    }
    cursor = to_abs[1] == ':' ? to_abs + 2 : to_abs;
    while (*cursor != '\0' && to_count < 512) {
        char *slash = cursor;
        while (*slash != '\0' && *slash != '/') slash++;
        if (slash > cursor) {
            to_parts[to_count++] = copy_cli_range(
                cursor, (size_t)(slash - cursor));
        }
        cursor = *slash == '\0' ? slash : slash + 1;
    }
    while (common < from_count && common < to_count &&
           strcmp(from_parts[common], to_parts[common]) == 0) {
        common++;
    }
    for (i = common; i < from_count; i++) length += 3;
    for (i = common; i < to_count; i++) {
        length += strlen(to_parts[i]) + 1;
    }
    result = (char *)malloc(length + 1);
    if (result == NULL) {
        fputs("freya: out of memory\n", stderr);
        exit(2);
    }
    result[0] = '\0';
    for (i = common; i < from_count; i++) {
        strcat(result, "../");
    }
    for (i = common; i < to_count; i++) {
        strcat(result, to_parts[i]);
        strcat(result, "/");
    }
    for (i = 0; i < from_count; i++) free(from_parts[i]);
    for (i = 0; i < to_count; i++) free(to_parts[i]);
    free(from_abs);
    free(to_abs);
    return result;
}

/* Copies one file byte for byte, writing only when the
   destination differs. Used to place declared custom
   inputs inside a generated Bazel workspace, which cannot
   reference files outside itself. */
static int copy_file_if_changed(const char *source,
                                const char *destination) {
    FILE *in = fopen(source, "rb");
    unsigned char *data = NULL;
    size_t length = 0;
    size_t capacity = 0;
    int ok;
    GeneratedStamp previous =
        capture_generated_stamp(destination);
    if (in == NULL) return 0;
    for (;;) {
        size_t read;
        if (length + 65536 > capacity) {
            capacity = capacity == 0 ? 131072 : capacity * 2;
            data = (unsigned char *)realloc(data, capacity);
            if (data == NULL) {
                fclose(in);
                return 0;
            }
        }
        read = fread(data + length, 1, 65536, in);
        length += read;
        if (read < 65536) break;
    }
    fclose(in);
    {
        FILE *existing = fopen(destination, "rb");
        int identical = 0;
        if (existing != NULL) {
            unsigned char *old =
                (unsigned char *)malloc(length + 1);
            if (old != NULL) {
                size_t read = fread(old, 1, length + 1, existing);
                identical = read == length &&
                            memcmp(old, data, length) == 0;
                free(old);
            }
            fclose(existing);
        }
        if (identical) {
            free(data);
            return 1;
        }
    }
    if (!make_parent_directories(destination)) {
        free(data);
        return 0;
    }
    {
        FILE *out = fopen(destination, "wb");
        if (out == NULL) {
            free(data);
            return 0;
        }
        ok = length == 0 ||
             fwrite(data, 1, length, out) == length;
        ok = fclose(out) == 0 && ok;
    }
    free(data);
    return ok && stamp_generated_file(destination, previous);
}

static const char *backend_name(FreyaBuildBackend backend) {
    switch (backend) {
    case FREYA_BUILD_BACKEND_BAZEL:
        return "bazel";
    case FREYA_BUILD_BACKEND_NATIVE:
        return "native";
    case FREYA_BUILD_BACKEND_CMAKE:
    default:
        return "cmake";
    }
}

static const char *profile_name(FreyaBuildProfile profile) {
    return profile == FREYA_BUILD_PROFILE_DEBUG ? "debug"
                                                : "release";
}

static const char *declared_kind_name(FreyaDeclaredKind kind) {
    switch (kind) {
    case FREYA_DECLARED_LIBRARY:
        return "freya_library";
    case FREYA_DECLARED_CUSTOM:
        return "custom_action";
    case FREYA_DECLARED_BINARY:
    default:
        return "freya_binary";
    }
}

/* The build.frey form: analyze the declared graph in the
   sandbox, prepare it, apply explicit CLI overrides, and
   build with the selected backend. CMake and Bazel render
   the merged graph and run only under --configure/--build;
   native executes the action graph. */
static int build_declared(const BuildOptions *options) {
    const char *build_file =
        options->file == NULL ? "build.frey" : options->file;
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaDeclaredGraph graph;
    FreyaCppProject project;
    char *owned_out_dir = NULL;
    const char *out_dir = options->out_dir;
    int status;
    size_t i;
    freya_diag_init(&diags);
    status = freya_analyze_build_file(arena, build_file, &graph,
                                      &diags);
    if (status == 2) {
        if (options->file == NULL) {
            fprintf(stderr,
                    "freya build: build.frey is required; add "
                    "one declaring the project targets (freya "
                    "pkg init creates it in a new directory), "
                    "or name another build file with --file\n");
        } else {
            fprintf(stderr,
                    "freya build: cannot read '%s'\n",
                    build_file);
        }
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 2;
    }
    if (status != 0) {
        freya_diag_print(&diags, build_file, stderr);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 1;
    }
    if (options->backend_set) graph.backend = options->backend;
    if (options->profile_set) {
        graph.profile = options->profile;
        for (i = 0; i < graph.target_count; i++) {
            graph.targets[i].profile = options->profile;
            graph.targets[i].profile_explicit = 1;
        }
    }
    if (freya_declared_graph_prepare(arena, &graph, &diags) !=
        0) {
        freya_diag_print(&diags, build_file, stderr);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 1;
    }
    if (options->selected != NULL &&
        freya_declared_graph_retain(arena, &graph,
                                    options->selected,
                                    &diags) != 0) {
        freya_diag_print(&diags, build_file, stderr);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 1;
    }
    if (out_dir == NULL) {
        owned_out_dir = join_path(
            strcmp(graph.root, ".") == 0 ? "." : graph.root,
            "build");
        if (owned_out_dir == NULL) {
            fputs("freya: out of memory\n", stderr);
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
            return 2;
        }
        out_dir = owned_out_dir;
    }
    if (graph.backend != FREYA_BUILD_BACKEND_NATIVE &&
        (options->toolchain != NULL || options->cxx != NULL ||
         options->ar != NULL ||
         options->target_triple != NULL ||
         options->sysroot != NULL)) {
        fprintf(stderr,
                "freya build: toolchain options need the "
                "native backend; the %s backend selects its "
                "toolchain itself\n",
                backend_name(graph.backend));
        free(owned_out_dir);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 2;
    }
    if (graph.backend == FREYA_BUILD_BACKEND_NATIVE &&
        (options->configure || options->build ||
         options->generator != NULL)) {
        fputs("freya build: the native backend builds "
              "directly; --configure, --build, and "
              "--generator belong to the cmake and bazel "
              "backends\n",
              stderr);
        free(owned_out_dir);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 2;
    }
    if (graph.backend == FREYA_BUILD_BACKEND_BAZEL &&
        options->configure) {
        fputs("freya build: bazel has no configure step; "
              "use --build to build the generated "
              "workspace\n",
              stderr);
        free(owned_out_dir);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 2;
    }
    if (options->generator != NULL &&
        graph.backend != FREYA_BUILD_BACKEND_CMAKE) {
        fputs("freya build: --generator names a CMake "
              "generator and needs the cmake backend\n",
              stderr);
        free(owned_out_dir);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 2;
    }
    if (options->explain &&
        graph.backend != FREYA_BUILD_BACKEND_NATIVE) {
        printf("backend %s, profile %s, out-dir %s\n",
               backend_name(graph.backend),
               profile_name(graph.profile), out_dir);
        for (i = 0; i < graph.target_count; i++) {
            const FreyaDeclaredTarget *target =
                &graph.targets[i];
            size_t j;
            printf("%s %s (%s profile)", target->name,
                   declared_kind_name(target->kind),
                   profile_name(target->profile));
            if (target->entry != NULL) {
                printf(" entry %s", target->entry);
            }
            if (target->deps.count > 0) {
                printf(" deps");
                for (j = 0; j < target->deps.count; j++) {
                    printf(" :%s", target->deps.items[j]);
                }
            }
            printf("\n");
        }
        printf("would write %s/%s and generated sources "
               "under %s/gen/\n",
               out_dir,
               freya_build_backend_filename(graph.backend),
               out_dir);
        free(owned_out_dir);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 0;
    }
    if (graph.backend == FREYA_BUILD_BACKEND_NATIVE) {
        {
            FreyaNativeBuildOptions native_options;
            memset(&native_options, 0, sizeof native_options);
            /* build.frey config is the project default;
               CLI options override it for one invocation. */
            native_options.jobs =
                options->jobs != 4 || graph.jobs == 0
                    ? options->jobs
                    : graph.jobs;
            native_options.explain = options->explain;
            native_options.toolchain =
                options->toolchain != NULL
                    ? options->toolchain
                    : graph.toolchain;
            native_options.cxx = options->cxx != NULL
                                     ? options->cxx
                                     : graph.cxx;
            native_options.ar = options->ar != NULL
                                    ? options->ar
                                    : graph.ar;
            native_options.target_triple =
                options->target_triple != NULL
                    ? options->target_triple
                    : graph.target_triple;
            native_options.sysroot =
                options->sysroot != NULL ? options->sysroot
                                         : graph.sysroot;
            native_options.cache_dir = graph.cache_dir;
            native_options.freya_executable =
                options->freya_executable;
            status = freya_build_native(arena, &graph, out_dir,
                                        native_options, &diags);
            if (freya_diag_has_errors(&diags)) {
                freya_diag_print(&diags, build_file, stderr);
            }
        }
        free(owned_out_dir);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return status;
    }
    {
        char *custom_prefix =
            graph.backend == FREYA_BUILD_BACKEND_CMAKE
                ? relative_prefix(out_dir, graph.root)
                : copy_cli_string("");
        int generated;
        if (custom_prefix == NULL) {
            fprintf(stderr,
                    "freya build: output directory '%s' "
                    "and project root '%s' are on "
                    "different drives; custom actions "
                    "cannot name their inputs from the "
                    "generated project\n",
                    out_dir, graph.root);
            free(owned_out_dir);
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
            return 2;
        }
        generated = freya_generate_declared_project(
            arena, &graph, graph.backend, custom_prefix, &diags,
            &project);
        free(custom_prefix);
        if (!generated) {
            freya_diag_print(&diags, build_file, stderr);
            free(owned_out_dir);
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
            return 1;
        }
    }
    for (i = 0; i < project.file_count; i++) {
        char *file_path =
            join_path(out_dir, project.files[i].path);
        if (file_path == NULL) {
            fputs("freya: out of memory\n", stderr);
            freya_cpp_project_free(&project);
            free(owned_out_dir);
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
            return 2;
        }
        if (!make_parent_directories(file_path) ||
            !write_text_file_if_changed(
                file_path, project.files[i].content)) {
            fprintf(stderr, "freya: cannot write '%s'\n",
                    file_path);
            free(file_path);
            freya_cpp_project_free(&project);
            free(owned_out_dir);
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
            return 2;
        }
        free(file_path);
    }
    if (graph.backend == FREYA_BUILD_BACKEND_BAZEL) {
        /* A Bazel workspace cannot reference files outside
           itself: declared custom inputs that no action
           produces are copied into the generated workspace
           at their declared paths. */
        for (i = 0; i < graph.target_count; i++) {
            const FreyaDeclaredTarget *target =
                &graph.targets[i];
            size_t j;
            if (target->kind != FREYA_DECLARED_CUSTOM) {
                continue;
            }
            for (j = 0; j < target->inputs.count; j++) {
                const char *input = target->inputs.items[j];
                int produced = 0;
                size_t m;
                char *source;
                char *destination;
                for (m = 0; m < graph.target_count; m++) {
                    if (freya_declared_list_contains(
                            &graph.targets[m].outputs, input)) {
                        produced = 1;
                    }
                }
                if (produced) continue;
                source = join_path(graph.root, input);
                destination = join_path(out_dir, input);
                if (source == NULL || destination == NULL ||
                    !copy_file_if_changed(source, destination)) {
                    fprintf(stderr,
                            "freya: cannot copy custom "
                            "input '%s' into '%s'\n",
                            input, out_dir);
                    free(source);
                    free(destination);
                    freya_cpp_project_free(&project);
                    free(owned_out_dir);
                    freya_declared_graph_free(&graph);
                    freya_arena_free(arena);
                    return 2;
                }
                free(source);
                free(destination);
            }
        }
    }
    if (project.uses_support_bundle) {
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
            !make_parent_directories(archive_path) ||
            !write_support_bundle_if_changed(archive_path)) {
            fprintf(stderr, "freya: cannot write '%s'\n",
                    archive_path == NULL ? out_dir
                                         : archive_path);
            free(archive_path);
            freya_cpp_project_free(&project);
            free(owned_out_dir);
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
            return 2;
        }
        free(archive_path);
    }
    printf("wrote %s (%s backend, %s profile)\n", out_dir,
           backend_name(graph.backend),
           profile_name(graph.profile));
    freya_cpp_project_free(&project);
    status = 0;
    if ((options->configure || options->build) &&
        graph.backend == FREYA_BUILD_BACKEND_CMAKE) {
        char *build_dir = join_path(out_dir, "build");
        char *build_type = (char *)(graph.profile ==
                                            FREYA_BUILD_PROFILE_DEBUG
                                        ? "-DCMAKE_BUILD_TYPE=Debug"
                                        : "-DCMAKE_BUILD_TYPE=Release");
        char *config = (char *)(graph.profile ==
                                        FREYA_BUILD_PROFILE_DEBUG
                                    ? "Debug"
                                    : "Release");
        char *configure_argv[9];
        int at = 0;
        if (build_dir == NULL) {
            fputs("freya: out of memory\n", stderr);
            free(owned_out_dir);
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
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
            char *build_argv[8];
            int bat = 0;
            build_argv[bat++] = (char *)"cmake";
            build_argv[bat++] = (char *)"--build";
            build_argv[bat++] = build_dir;
            build_argv[bat++] = (char *)"--config";
            build_argv[bat++] = config;
            if (options->selected != NULL) {
                build_argv[bat++] = (char *)"--target";
                build_argv[bat++] = (char *)options->selected;
            }
            build_argv[bat] = NULL;
            status = run_external(build_argv);
        }
        free(build_dir);
    } else if (options->build &&
               graph.backend == FREYA_BUILD_BACKEND_BAZEL) {
        char *label = NULL;
        char *build_argv[4];
        if (options->selected != NULL) {
            size_t length = strlen(options->selected) + 3;
            label = (char *)malloc(length);
            if (label == NULL) {
                fputs("freya: out of memory\n", stderr);
                free(owned_out_dir);
                freya_declared_graph_free(&graph);
                freya_arena_free(arena);
                return 2;
            }
            snprintf(label, length, "//:%s", options->selected);
        }
        build_argv[0] = (char *)"bazel";
        build_argv[1] = (char *)"build";
        build_argv[2] = label == NULL ? (char *)"//..." : label;
        build_argv[3] = NULL;
        status = run_external_in(build_argv, out_dir);
        free(label);
    }
    free(owned_out_dir);
    freya_declared_graph_free(&graph);
    freya_arena_free(arena);
    return status == 0 ? 0 : 2;
}

/* The single-entry native form: one declared target
   synthesized from the entry module, executed by the same
   native executor as a build.frey graph. The artifact
   lands in --out-dir, defaulting to "<stem>-native" beside
   the entry. */
static int build_native_entry(const BuildOptions *options) {
    const char *path = options->path;
    const char *slash = strrchr(path, '/');
    const char *backslash = strrchr(path, '\\');
    const char *separator = slash;
    const char *base;
    char *root;
    char *name = NULL;
    char *owned_dir = NULL;
    const char *out_dir = options->out_dir;
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaDeclaredGraph graph;
    FreyaDeclaredTarget *target;
    FreyaNativeBuildOptions native_options;
    int status;
    if (backslash != NULL &&
        (separator == NULL || backslash > separator)) {
        separator = backslash;
    }
    base = separator == NULL ? path : separator + 1;
    root = separator == NULL
               ? copy_cli_string(".")
               : copy_cli_range(path,
                                (size_t)(separator - path));
    if (root[0] == '\0') {
        free(root);
        root = copy_cli_string("/");
    }
    if (options->project_name != NULL) {
        name = copy_cli_string(options->project_name);
    } else {
        size_t length = strlen(base);
        if (length > 5 &&
            strcmp(base + length - 5, ".frey") == 0) {
            length -= 5;
        }
        name = copy_cli_range(base, length);
    }
    memset(&graph, 0, sizeof graph);
    graph.root = root;
    graph.build_file = copy_cli_string(path);
    graph.project_name = copy_cli_string(name);
    graph.backend = FREYA_BUILD_BACKEND_NATIVE;
    graph.profile = options->profile;
    target = freya_declared_graph_add_target(&graph);
    target->name = copy_cli_string(name);
    target->kind = options->kind != NULL &&
                           strcmp(options->kind,
                                  "library") == 0
                       ? FREYA_DECLARED_LIBRARY
                       : FREYA_DECLARED_BINARY;
    target->entry = copy_cli_string(base);
    target->profile = options->profile;
    target->profile_explicit = 1;
    freya_declared_list_add(&graph.common_inputs, base);
    freya_diag_init(&diags);
    if (freya_declared_graph_prepare(arena, &graph, &diags) !=
        0) {
        freya_diag_print(&diags, path, stderr);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        free(name);
        return 1;
    }
    if (out_dir == NULL) {
        char *stem_dir = default_project_dir(path);
        size_t length = strlen(stem_dir);
        owned_dir = (char *)malloc(length + 4);
        if (owned_dir == NULL) {
            fputs("freya: out of memory\n", stderr);
            free(stem_dir);
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
            free(name);
            return 2;
        }
        memcpy(owned_dir, stem_dir, length - 4);
        memcpy(owned_dir + length - 4, "-native", 8);
        free(stem_dir);
        out_dir = owned_dir;
    }
    memset(&native_options, 0, sizeof native_options);
    native_options.jobs = options->jobs;
    native_options.explain = options->explain;
    native_options.toolchain = options->toolchain;
    native_options.cxx = options->cxx;
    native_options.ar = options->ar;
    native_options.target_triple = options->target_triple;
    native_options.sysroot = options->sysroot;
    native_options.freya_executable = options->freya_executable;
    status = freya_build_native(arena, &graph, out_dir,
                                native_options, &diags);
    if (freya_diag_has_errors(&diags)) {
        freya_diag_print(&diags, path, stderr);
    }
    free(owned_dir);
    free(name);
    freya_declared_graph_free(&graph);
    freya_arena_free(arena);
    return status;
}

int freya_build_command(int argc, char **argv) {
    BuildOptions options;
    int i;
    memset(&options, 0, sizeof options);
    options.backend = FREYA_BUILD_BACKEND_CMAKE;
    options.profile = FREYA_BUILD_PROFILE_RELEASE;
    options.jobs = 4;
    options.freya_executable = argc > 0 ? argv[0] : "freya";
    for (i = 2; i < argc; i++) {
        const char *arg = argv[i];
        const char *value = NULL;
        /* Options taking a value, as "--name value" or
           "--name=value". */
        static const char *const value_options[] = {
            "--target",    "--backend", "--out-dir",
            "--profile",   "--name",    "--generator",
            "--file",      "--kind",    "--toolchain",
            "--cxx",       "--ar",      "--target-triple",
            "--sysroot",   "--jobs",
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
                    options.backend_set = 1;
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
                                "backends are 'cmake', "
                                "'bazel', and 'native'\n",
                                value);
                        return 2;
                    }
                } else if (v == 2) {
                    options.out_dir = value;
                } else if (v == 3) {
                    options.profile_set = 1;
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
                } else if (v == 5) {
                    options.generator = value;
                } else if (v == 6) {
                    options.file = value;
                } else if (v == 7) {
                    if (strcmp(value, "binary") != 0 &&
                        strcmp(value, "library") != 0) {
                        fprintf(stderr,
                                "freya build: unsupported "
                                "kind '%s'; supported kinds "
                                "are 'binary' and "
                                "'library'\n",
                                value);
                        return 2;
                    }
                    options.kind = value;
                } else if (v == 8) {
                    if (strcmp(value, "gnu") != 0 &&
                        strcmp(value, "msvc") != 0) {
                        fprintf(stderr,
                                "freya build: unsupported "
                                "toolchain '%s'; supported "
                                "toolchains are 'gnu' and "
                                "'msvc'\n",
                                value);
                        return 2;
                    }
                    options.toolchain = value;
                } else if (v == 9) {
                    options.cxx = value;
                } else if (v == 10) {
                    options.ar = value;
                } else if (v == 11) {
                    options.target_triple = value;
                } else if (v == 12) {
                    options.sysroot = value;
                } else {
                    char *end = NULL;
                    long jobs = strtol(value, &end, 10);
                    if (end == value || *end != '\0' ||
                        jobs < 1 || jobs > 1024) {
                        fprintf(stderr,
                                "freya build: --jobs "
                                "expects a positive "
                                "integer, found '%s'\n",
                                value);
                        return 2;
                    }
                    options.jobs = (int)jobs;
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
        } else if (strcmp(arg, "-j") == 0 ||
                   (arg[0] == '-' && arg[1] == 'j' &&
                    arg[2] != '\0')) {
            const char *jobs_text;
            char *end = NULL;
            long jobs;
            if (strcmp(arg, "-j") == 0) {
                if (i + 1 >= argc) {
                    fputs("freya build: -j expects a value\n",
                          stderr);
                    freya_cli_print_usage(stderr);
                    return 2;
                }
                jobs_text = argv[++i];
            } else {
                jobs_text = arg + 2;
            }
            jobs = strtol(jobs_text, &end, 10);
            if (end == jobs_text || *end != '\0' || jobs < 1 ||
                jobs > 1024) {
                fprintf(stderr,
                        "freya build: -j expects a positive "
                        "integer, found '%s'\n",
                        jobs_text);
                return 2;
            }
            options.jobs = (int)jobs;
        } else if (strcmp(arg, "--single-file") == 0) {
            options.single_file = 1;
        } else if (strcmp(arg, "--configure") == 0) {
            options.configure = 1;
        } else if (strcmp(arg, "--build") == 0) {
            options.build = 1;
        } else if (strcmp(arg, "--explain") == 0) {
            options.explain = 1;
        } else if (strcmp(arg, "--generate-only") == 0) {
            options.generate_only = 1;
        } else if (arg[0] == '-' && arg[1] != '\0') {
            fprintf(stderr, "freya build: unknown option '%s'\n",
                    arg);
            freya_cli_print_usage(stderr);
            return 2;
        } else if (options.path != NULL) {
            fputs("freya build: exactly one input file or "
                  "target is expected\n",
                  stderr);
            freya_cli_print_usage(stderr);
            return 2;
        } else {
            options.path = arg;
        }
    }
    if (options.target == NULL) {
        /* The build.frey form. The positional argument, when
           present, names one declared target; a .frey path
           here is almost certainly the C++ form missing
           --target cpp, so say so. */
        if (options.single_file || options.output_path != NULL ||
            options.project_name != NULL ||
            options.kind != NULL || options.generate_only) {
            fputs("freya build: --single-file, -o, --name, "
                  "--kind, and --generate-only belong to "
                  "the --target cpp form; a build.frey "
                  "graph declares its targets\n",
                  stderr);
            return 2;
        }
        if (options.path != NULL) {
            size_t length = strlen(options.path);
            if (length > 5 &&
                strcmp(options.path + length - 5, ".frey") ==
                    0) {
                fprintf(stderr,
                        "freya build: '%s' is a Freya "
                        "module; build it with --target "
                        "cpp, or name it with --file when "
                        "it is a build file\n",
                        options.path);
                return 2;
            }
            options.selected = options.path;
            options.path = NULL;
        }
        if (options.generator != NULL && !options.configure &&
            !options.build) {
            fputs("freya build: --generator only applies "
                  "with --configure or --build\n",
                  stderr);
            return 2;
        }
        return build_declared(&options);
    }
    if (strcmp(options.target, "cpp") != 0) {
        fprintf(stderr,
                "freya build: unsupported target '%s'; the "
                "supported target is 'cpp'\n",
                options.target);
        return 2;
    }
    if (options.path == NULL) {
        fputs("freya build: --target cpp expects an input "
              "file\n",
              stderr);
        freya_cli_print_usage(stderr);
        return 2;
    }
    if (options.file != NULL) {
        fputs("freya build: --file names a build.frey graph "
              "and does not combine with --target cpp\n",
              stderr);
        return 2;
    }
    if (options.single_file) {
        if (options.out_dir != NULL ||
            options.project_name != NULL || options.kind != NULL ||
            options.configure || options.build ||
            options.generator != NULL || options.explain ||
            options.generate_only ||
            options.toolchain != NULL || options.cxx != NULL ||
            options.ar != NULL ||
            options.target_triple != NULL ||
            options.sysroot != NULL ||
            options.backend != FREYA_BUILD_BACKEND_CMAKE) {
            fputs("freya build: --single-file takes only -o; "
                  "project options (--backend, --out-dir, "
                  "--name, --kind, --configure, --build, "
                  "--generator, --explain, toolchain "
                  "options) need the project form\n",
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
    if (options.generate_only &&
        options.backend != FREYA_BUILD_BACKEND_NATIVE) {
        fputs("freya build: --generate-only writes the "
              "native backend's generated sources without "
              "executing them and needs --backend native\n",
              stderr);
        return 2;
    }
    if (options.backend == FREYA_BUILD_BACKEND_NATIVE &&
        !options.generate_only) {
        if (options.configure || options.build ||
            options.generator != NULL) {
            fputs("freya build: the native backend builds "
                  "directly; --configure, --build, and "
                  "--generator belong to the cmake and "
                  "bazel backends\n",
                  stderr);
            return 2;
        }
        return build_native_entry(&options);
    }
    if (options.explain || options.toolchain != NULL ||
        options.cxx != NULL || options.ar != NULL ||
        options.target_triple != NULL ||
        options.sysroot != NULL) {
        fputs("freya build: --explain and toolchain options "
              "need the native backend; the cmake and bazel "
              "backends select their toolchain themselves\n",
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
    if (options.configure &&
        options.backend != FREYA_BUILD_BACKEND_CMAKE) {
        fputs("freya build: --configure runs the CMake "
              "configure step and needs --backend cmake; "
              "bazel has no configure step\n",
              stderr);
        return 2;
    }
    if (options.build &&
        options.backend == FREYA_BUILD_BACKEND_NATIVE) {
        fputs("freya build: --build with --generate-only "
              "would both generate and build; drop "
              "--generate-only to build natively\n",
              stderr);
        return 2;
    }
    return build_project(&options);
}
