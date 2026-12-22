#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#else
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "freya/checker.h"
#include "freya/core.h"
#include "freya/compiler.h"
#include "freya/build_graph.h"
#include "freya/cpp_codegen.h"
#include "freya/jit.h"
#include "freya/vm.h"
#include "freya/loader.h"
#include "freya/tools.h"
#include "testing/runner.h"

/* Defined by BUILD.bazel from the MODULE.bazel module version;
   see FREYA_VERSION there. */
#ifndef FREYA_VERSION
#error "FREYA_VERSION must be defined by the build (see BUILD.bazel)"
#endif
#define FREYA_STRINGIFY_(value) #value
#define FREYA_STRINGIFY(value) FREYA_STRINGIFY_(value)

static void print_usage(FILE *out) {
    fputs("usage: freya run [--no-jit] <file.frey> [args...]\n"
          "       freya check <file.frey>\n"
          "       freya disasm [--ir] <file.frey>\n"
          "       freya build --target cpp <file.frey> "
          "[--backend cmake|bazel]\n"
          "                  [--out-dir <dir>] "
          "[--profile debug|release]\n"
          "                  [--name <name>] [--configure] "
          "[--build]\n"
          "                  [--generator <name>]\n"
          "       freya build --target cpp <file.frey> "
          "--single-file\n"
          "                  [-o <output.cpp>]\n"
          "       freya test [--no-jit] [--list] [--nocapture]\n"
          "                  [--filter <text>] [path ...]\n"
          "       freya fmt [--check] <file.frey> [file.frey ...]\n"
          "       freya repl\n"
          "       freya debug <file.frey>\n"
          "       freya pkg <init|add|install|vendor>\n"
          "       freya lsp\n"
          "       freya lint <file.frey> [...]\n"
          "       freya doc <file.frey>\n"
          "       freya bench [--runs N] <file.frey>\n"
          "       freya --help\n"
          "       freya --version\n",
          out);
}

typedef int (*CommandFn)(const char *path);
static int jit_enabled = 1;
static const char *const *program_args;
static size_t program_arg_count;

static int run_command(const char *path);
static int check_command(const char *path);
static int disasm_command(const char *path);

typedef struct {
    const char *name;
    CommandFn run;
} Command;

static const Command COMMANDS[] = {
    {"run", run_command},
    {"check", check_command},
    {"disasm", disasm_command},
};

/* Loads the entry module and its imports, then type-checks.
   Returns 0 and fills program/arena on success. */
static int load_program(const char *path, FreyaArena **arena_out,
                        FreyaProgram *program_out) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    int status;
    freya_diag_init(&diags);
    status = freya_load_program(arena, path, program_out, &diags);
    if (status == 2) {
        fprintf(stderr, "freya: cannot read '%s'\n", path);
        freya_arena_free(arena);
        return 2;
    }
    if (status == 0) {
        freya_check(arena, program_out, &diags);
    }
    if (freya_diag_has_errors(&diags)) {
        freya_diag_print(&diags, path, stderr);
        freya_arena_free(arena);
        return 1;
    }
    *arena_out = arena;
    return 0;
}

static int run_command(const char *path) {
    FreyaArena *arena = NULL;
    FreyaProgram program;
    FreyaDiagList diags;
    int status = load_program(path, &arena, &program);
    if (status != 0) {
        return status;
    }
    freya_diag_init(&diags);
    {
        FreyaCompiledProgram *compiled =
            freya_compile(arena, &program, &diags);
        if (compiled == NULL) {
            freya_diag_print(&diags, path, stderr);
            freya_arena_free(arena);
            return 1;
        }
        {
            FreyaVmOptions options;

            memset(&options, 0, sizeof options);
            options.jit_enabled = jit_enabled;
            options.jit_threshold = FREYA_JIT_DEFAULT_THRESHOLD;
            options.program_args = program_args;
            options.program_arg_count = program_arg_count;
            options.jit =
                jit_enabled ? freya_jit_interface() : NULL;
            status = freya_vm_run_with_options(arena, compiled, &diags,
                                               stdout, options, NULL);
        }
        freya_compiled_program_free(compiled);
    }
    if (freya_diag_has_errors(&diags)) {
        freya_diag_print(&diags, path, stderr);
        status = 1;
    }
    freya_arena_free(arena);
    return status;
}

static int disasm_ir_command(const char *path) {
    FreyaArena *arena = NULL;
    FreyaProgram program;
    FreyaDiagList diags;
    FreyaIrProgram ir;
    int status = load_program(path, &arena, &program);
    if (status != 0) {
        return status;
    }
    freya_diag_init(&diags);
    if (!freya_lower_to_ir(arena, &program, &diags, &ir)) {
        freya_diag_print(&diags, path, stderr);
        freya_arena_free(arena);
        return 1;
    }
    freya_ir_print(&ir, stdout);
    freya_arena_free(arena);
    return 0;
}

static int disasm_command(const char *path) {
    FreyaArena *arena = NULL;
    FreyaProgram program;
    FreyaDiagList diags;
    FreyaCompiledProgram *compiled;
    int status = load_program(path, &arena, &program);
    if (status != 0) {
        return status;
    }
    freya_diag_init(&diags);
    compiled = freya_compile(arena, &program, &diags);
    if (compiled == NULL) {
        freya_diag_print(&diags, path, stderr);
        freya_arena_free(arena);
        return 1;
    }
    freya_disasm(compiled, stdout);
    freya_compiled_program_free(compiled);
    freya_arena_free(arena);
    return 0;
}

static int check_command(const char *path) {
    FreyaArena *arena = NULL;
    FreyaProgram program;
    int status = load_program(path, &arena, &program);
    if (status == 0) {
        freya_arena_free(arena);
    }
    return status;
}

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

/* Writes text only when the file content differs, so
   regenerating a project after touching one module leaves
   every other file's timestamp untouched and the build
   system recompiles only that module's translation unit.
   Returns 1 on success (written or already identical). */
static int write_text_file_if_changed(const char *path,
                                      const char *text) {
    size_t length = strlen(text);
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
    return write_text_file(path, text);
}

/* The support archive, written only when its bytes differ,
   for the same incremental reason as the text files. */
static int write_support_bundle_if_changed(const char *path) {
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
    return freya_cpp_support_bundle_write(path);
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
    int status;
    if (output_path == NULL) {
        owned_output = default_cpp_output(path);
        if (owned_output == NULL) {
            fputs("freya: out of memory\n", stderr);
            return 2;
        }
        output_path = owned_output;
    }
    status = load_program(path, &arena, &program);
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
    if (generated.uses_support_bundle) {
        char *bundle_path = support_bundle_path(output_path);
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
        if (!freya_cpp_support_bundle_write(bundle_path)) {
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
    if (!write_text_file(output_path, generated.source)) {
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
    status = load_program(path, &arena, &program);
    if (status != 0) {
        free(owned_dir);
        return status;
    }
    project_options.backend = options->backend;
    project_options.profile = options->profile;
    project_options.project_name = options->project_name;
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

static int build_command(int argc, char **argv) {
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
                    print_usage(stderr);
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
                print_usage(stderr);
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
            print_usage(stderr);
            return 2;
        } else if (options.path != NULL) {
            fputs("freya build: exactly one input file is "
                  "expected\n",
                  stderr);
            print_usage(stderr);
            return 2;
        } else {
            options.path = arg;
        }
    }
    if (options.target == NULL || options.path == NULL) {
        fputs("freya build: --target and an input file are "
              "required\n",
              stderr);
        print_usage(stderr);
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

static int test_command(int argc, char **argv) {
    FreyaTestOptions options;
    const char **paths;
    size_t path_count = 0;
    int i;
    int only_paths = 0;
    options.filter = NULL;
    options.list_only = 0;
    options.nocapture = 0;
    options.jit_enabled = 1;
    paths = (const char **)malloc(
        (size_t)(argc > 2 ? argc - 2 : 1) * sizeof *paths);
    if (paths == NULL) {
        fputs("freya: out of memory\n", stderr);
        return 2;
    }
    for (i = 2; i < argc; i++) {
        const char *arg = argv[i];
        if (!only_paths && strcmp(arg, "--") == 0) {
            only_paths = 1;
        } else if (!only_paths && strcmp(arg, "--no-jit") == 0) {
            options.jit_enabled = 0;
        } else if (!only_paths && strcmp(arg, "--list") == 0) {
            options.list_only = 1;
        } else if (!only_paths && strcmp(arg, "--nocapture") == 0) {
            options.nocapture = 1;
        } else if (!only_paths && strcmp(arg, "--filter") == 0) {
            if (i + 1 >= argc) {
                fputs("freya test: --filter expects a value\n",
                      stderr);
                print_usage(stderr);
                free(paths);
                return 2;
            }
            options.filter = argv[++i];
        } else if (!only_paths &&
                   strncmp(arg, "--filter=", 9) == 0) {
            options.filter = arg + 9;
        } else if (!only_paths && arg[0] == '-' && arg[1] != '\0') {
            fprintf(stderr, "freya test: unknown option '%s'\n", arg);
            print_usage(stderr);
            free(paths);
            return 2;
        } else {
            paths[path_count++] = arg;
        }
    }
    i = freya_test_command(paths, path_count, options);
    free(paths);
    return i;
}

int main(int argc, char **argv) {
    size_t i;
#if defined(_WIN32)
    /* Binary mode on the standard streams: print terminates lines
       with one LF byte and writes string data exactly, with no C
       library text-mode translation turning LF into CRLF or an
       embedded CRLF into CR CR LF. io.read_line likewise sees
       the raw LF, CRLF, or CR terminators and handles each. */
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
#endif
    if (argc == 2 &&
        (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        print_usage(stdout);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        puts("freya " FREYA_STRINGIFY(FREYA_VERSION));
        return 0;
    }
    if (argc >= 4 && strcmp(argv[1], "run") == 0 &&
        strcmp(argv[2], "--no-jit") == 0) {
        jit_enabled = 0;
        program_args = (const char *const *)(argv + 4);
        program_arg_count = (size_t)(argc - 4);
        return run_command(argv[3]);
    }
    if (argc >= 2 && strcmp(argv[1], "build") == 0) {
        return build_command(argc, argv);
    }
    if (argc >= 2 && strcmp(argv[1], "test") == 0) {
        return test_command(argc, argv);
    }
    if (argc >= 2 && strcmp(argv[1], "fmt") == 0) {
        return freya_fmt_command(argc, argv, stdout, stderr);
    }
    if (argc == 2 && strcmp(argv[1], "repl") == 0) {
        return freya_repl_command(stdin, stdout, stderr);
    }
    if (argc == 3 && strcmp(argv[1], "debug") == 0) {
        return freya_debug_command(argv[2], stdin, stdout, stderr);
    }
    if (argc >= 2 && strcmp(argv[1], "lint") == 0) {
        return freya_lint_command(argc, argv, stdout, stderr);
    }
    if (argc >= 2 && strcmp(argv[1], "doc") == 0) {
        return freya_doc_command(argc, argv, stdout, stderr);
    }
    if (argc >= 3 && strcmp(argv[1], "bench") == 0) {
        int runs = 5;
        int at = 2;
        int r;
        struct timespec start;
        struct timespec finish;
        double elapsed;
        if (argc >= 5 && strcmp(argv[2], "--runs") == 0) {
            runs = atoi(argv[3]);
            at = 4;
        }
        if (runs < 1 || at >= argc) {
            print_usage(stderr);
            return 2;
        }
        timespec_get(&start, TIME_UTC);
        for (r = 0; r < runs; r++) {
            int status = run_command(argv[at]);
            if (status != 0) {
                return status;
            }
        }
        timespec_get(&finish, TIME_UTC);
        elapsed = (double)(finish.tv_sec - start.tv_sec) +
                  (double)(finish.tv_nsec - start.tv_nsec) / 1e9;
        printf("bench: %d runs, %.3f ms per run\n", runs,
               elapsed * 1000.0 / runs);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "lsp") == 0) {
        return freya_lsp_command(stdin, stdout, stderr);
    }
    if (argc >= 2 && strcmp(argv[1], "pkg") == 0) {
        return freya_pkg_command(argc, argv, stdout, stderr);
    }
    if (argc == 4 && strcmp(argv[1], "disasm") == 0 &&
        strcmp(argv[2], "--ir") == 0) {
        return disasm_ir_command(argv[3]);
    }
    if (argc >= 3 && strcmp(argv[1], "run") == 0) {
        program_args = (const char *const *)(argv + 3);
        program_arg_count = (size_t)(argc - 3);
        return run_command(argv[2]);
    }
    if (argc != 3) {
        print_usage(stderr);
        return 2;
    }
    for (i = 0; i < sizeof COMMANDS / sizeof COMMANDS[0]; i++) {
        if (strcmp(argv[1], COMMANDS[i].name) == 0) {
            return COMMANDS[i].run(argv[2]);
        }
    }
    fprintf(stderr, "freya: unknown command '%s'\n", argv[1]);
    print_usage(stderr);
    return 2;
}
