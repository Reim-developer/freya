#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

#include "freya/checker.h"
#include "freya/core.h"
#include "freya/compiler.h"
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
          "[-o <output.cpp>]\n"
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
        output = (char *)malloc(length - 1);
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

static int build_command(int argc, char **argv) {
    const char *target = NULL;
    const char *output_path = NULL;
    const char *path = NULL;
    char *owned_output = NULL;
    int i;
    for (i = 2; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--target") == 0) {
            if (i + 1 >= argc) {
                fputs("freya build: --target expects a value\n",
                      stderr);
                print_usage(stderr);
                return 2;
            }
            target = argv[++i];
        } else if (strncmp(arg, "--target=", 9) == 0) {
            target = arg + 9;
        } else if (strcmp(arg, "-o") == 0) {
            if (i + 1 >= argc) {
                fputs("freya build: -o expects a value\n", stderr);
                print_usage(stderr);
                return 2;
            }
            output_path = argv[++i];
        } else if (arg[0] == '-' && arg[1] != '\0') {
            fprintf(stderr, "freya build: unknown option '%s'\n",
                    arg);
            print_usage(stderr);
            return 2;
        } else if (path != NULL) {
            fputs("freya build: exactly one input file is "
                  "expected\n",
                  stderr);
            print_usage(stderr);
            return 2;
        } else {
            path = arg;
        }
    }
    if (target == NULL || path == NULL) {
        fputs("freya build: --target and an input file are "
              "required\n",
              stderr);
        print_usage(stderr);
        return 2;
    }
    if (strcmp(target, "cpp") != 0) {
        fprintf(stderr,
                "freya build: unsupported target '%s'; the "
                "supported target is 'cpp'\n",
                target);
        return 2;
    }
    if (output_path == NULL) {
        owned_output = default_cpp_output(path);
        if (owned_output == NULL) {
            fputs("freya: out of memory\n", stderr);
            return 2;
        }
        output_path = owned_output;
    }
    {
        FreyaArena *arena = NULL;
        FreyaProgram program;
        FreyaDiagList diags;
        FreyaCppOutput generated;
        int status = load_program(path, &arena, &program);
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
           file claiming a sibling that is not there. The
           output path itself must not be the archive path:
           the two writes would destroy each other. */
        if (generated.uses_support_bundle) {
            char *bundle_path =
                support_bundle_path(output_path);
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
                        "archive path; choose another -o "
                        "path\n",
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
    }
    free(owned_output);
    return 0;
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
