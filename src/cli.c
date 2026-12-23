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
#include "freya/jit.h"
#include "freya/vm.h"
#include "freya/loader.h"
#include "freya/tools.h"
#include "build_daemon_internal.h"
#include "freya/build_file.h"
#include "cli_internal.h"
#include "testing/runner.h"

/* Defined by BUILD.bazel from the MODULE.bazel module version;
   see FREYA_VERSION there. */
#ifndef FREYA_VERSION
#error "FREYA_VERSION must be defined by the build (see BUILD.bazel)"
#endif
#define FREYA_STRINGIFY_(value) #value
#define FREYA_STRINGIFY(value) FREYA_STRINGIFY_(value)

void freya_cli_print_usage(FILE *out) {
    fputs("usage: freya run [--no-jit] <file.frey> [args...]\n"
          "       freya check <file.frey>\n"
          "       freya disasm [--ir] <file.frey>\n"
          "       freya build [target] [--file <build.frey>]\n"
          "                  [--backend cmake|bazel|native]\n"
          "                  [--out-dir <dir>] "
          "[--profile debug|release]\n"
          "                  [--configure] [--build] "
          "[--explain] [-j <jobs>]\n"
          "                  [--hermetic|--no-hermetic]\n"
          "                  [--remote-cache <url>]\n"
          "                  [--remote-cache-auth-env "
          "<name>]\n"
          "                  [--remote-worker <host:port>]\n"
          "                  [--remote-worker-auth-env "
          "<name>]\n"
          "                  [--no-remote-worker]\n"
          "                  [--cache-dir <dir>] "
          "[--daemon|--no-daemon]\n"
          "       freya build --target cpp <file.frey> "
          "[--backend cmake|bazel|native]\n"
          "                  [--out-dir <dir>] "
          "[--profile debug|release]\n"
          "                  [--name <name>] "
          "[--kind binary|library]\n"
          "                  [--configure] [--build] "
          "[--generator <name>]\n"
          "       freya build --target cpp <file.frey> "
          "--single-file\n"
          "                  [-o <output.cpp>]\n"
          "       freya test [--no-jit] [--list] [--nocapture]\n"
          "                  [--filter <text>] [path ...]\n"
          "       freya fmt [--check] <file.frey> [file.frey ...]\n"
          "       freya repl\n"
          "       freya debug <file.frey>\n"
          "       freya new [name]\n"
          "       freya doctor\n"
          "       freya daemon <stop|status> "
          "[--file <build.frey>]\n"
          "       freya build-worker --listen <host:port>\n"
          "                  [--auth-env <name>]\n"
          "       freya pkg <add|install|vendor|update>\n"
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
static int load_program_impl(const char *path, int require_main,
                             FreyaArena **arena_out,
                             FreyaProgram *program_out,
                             FreyaDiagList *diags_out) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    int status;
    freya_diag_init(&diags);
    status = freya_load_program(arena, path, program_out, &diags);
    if (status == 2) {
        fprintf(stderr, "freya: error[E1102]: cannot read '%s'\n", path);
        freya_arena_free(arena);
        return 2;
    }
    if (status == 0) {
        FreyaCheckOptions options;
        memset(&options, 0, sizeof options);
        options.require_main = require_main;
        freya_check_with_options(arena, program_out, &diags,
                                 options);
    }
    if (freya_diag_has_errors(&diags)) {
        freya_diag_print(&diags, path, stderr);
        freya_arena_free(arena);
        return 1;
    }
    if (freya_diag_has_warnings(&diags)) {
        /* Warnings (deprecated, must_use) are reported once,
           here, and never block the build. */
        freya_diag_print(&diags, path, stderr);
    }
    *arena_out = arena;
    if (diags_out != NULL) {
        *diags_out = diags;
    }
    return 0;
}

int freya_cli_load_program_with_main(const char *path,
                                     int require_main,
                                     FreyaArena **arena_out,
                                     FreyaProgram *program_out) {
    return load_program_impl(path, require_main, arena_out,
                             program_out, NULL);
}

int freya_cli_load_program_diags(const char *path,
                                 FreyaArena **arena_out,
                                 FreyaProgram *program_out,
                                 FreyaDiagList *diags_out) {
    return load_program_impl(path, 1, arena_out, program_out,
                             diags_out);
}

int freya_cli_load_program(const char *path,
                           FreyaArena **arena_out,
                           FreyaProgram *program_out) {
    return freya_cli_load_program_with_main(path, 1, arena_out,
                                            program_out);
}

static int run_command(const char *path) {
    FreyaArena *arena = NULL;
    FreyaProgram program;
    FreyaDiagList diags;
    size_t printed_diags;
    int status =
        freya_cli_load_program_diags(path, &arena, &program, &diags);
    if (status != 0) {
        return status;
    }
    {
        printed_diags = diags.items.count;
        FreyaCompiledProgram *compiled =
            freya_compile(arena, &program, &diags);
        if (compiled == NULL) {
            freya_diag_print_from(&diags, path, stderr,
                                  printed_diags);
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
        freya_diag_print_from(&diags, path, stderr,
                              printed_diags);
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
    int status = freya_cli_load_program(path, &arena, &program);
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
    int status = freya_cli_load_program(path, &arena, &program);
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
    int status = freya_cli_load_program(path, &arena, &program);
    if (status == 0) {
        freya_arena_free(arena);
    }
    return status;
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
        fputs("freya: error[E1008]: out of memory\n", stderr);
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
                fputs("freya test: error[E1902]: --filter expects a value\n",
                      stderr);
                freya_cli_print_usage(stderr);
                free(paths);
                return 2;
            }
            options.filter = argv[++i];
        } else if (!only_paths &&
                   strncmp(arg, "--filter=", 9) == 0) {
            options.filter = arg + 9;
        } else if (!only_paths && arg[0] == '-' && arg[1] != '\0') {
            fprintf(stderr, "freya test: error[E1902]: unknown option '%s'\n", arg);
            freya_cli_print_usage(stderr);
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

/* The CLI entry point. On Windows the shipped freya.exe is
   a thin launcher and this function lives in
   libfreya.dll beside it (shared packaging, like
   Python's python.exe + python3xx.dll), so it is exported
   from the shared library; elsewhere the binary is static
   and main below calls it directly. */
#if defined(_WIN32) && defined(FREYA_SHARED_CLI)
#define FREYA_CLI_EXPORT __declspec(dllexport)
#else
#define FREYA_CLI_EXPORT
#endif
FREYA_CLI_EXPORT int freya_cli_main(int argc, char **argv) {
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
        freya_cli_print_usage(stdout);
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
        return freya_build_command(argc, argv);
    }
    if (argc >= 2 && strcmp(argv[1], "daemon") == 0) {
        return freya_daemon_command(argc, argv);
    }
    if (argc >= 2 &&
        strcmp(argv[1], "build-worker") == 0) {
        return freya_build_worker_command(argc, argv);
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
            freya_cli_print_usage(stderr);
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
    if (argc >= 2 && strcmp(argv[1], "doctor") == 0) {
        return freya_doctor_command(argc, argv, stdout,
                                    stderr);
    }
    if (argc >= 2 && strcmp(argv[1], "new") == 0) {
        return freya_new_command(argc, argv, stdout, stderr);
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
        freya_cli_print_usage(stderr);
        return 2;
    }
    for (i = 0; i < sizeof COMMANDS / sizeof COMMANDS[0]; i++) {
        if (strcmp(argv[1], COMMANDS[i].name) == 0) {
            return COMMANDS[i].run(argv[2]);
        }
    }
    fprintf(stderr, "freya: error[E1902]: unknown command '%s'\n", argv[1]);
    freya_cli_print_usage(stderr);
    return 2;
}

#if !defined(FREYA_SHARED_CLI)
int main(int argc, char **argv) {
    return freya_cli_main(argc, argv);
}
#endif
