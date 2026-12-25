#include <stdarg.h>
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

typedef int (*CommandFn)(int argc, char **argv);
static int jit_enabled = 1;
static const char *const *program_args;
static size_t program_arg_count;

static int run_command(const char *path);
static int check_command(const char *path);
static int disasm_command(const char *path);
static int disasm_ir_command(const char *path);
static int test_command(int argc, char **argv);

static int cmd_run(int argc, char **argv);
static int cmd_check(int argc, char **argv);
static int cmd_disasm(int argc, char **argv);
static int cmd_build(int argc, char **argv);
static int cmd_test(int argc, char **argv);
static int cmd_fmt(int argc, char **argv);
static int cmd_repl(int argc, char **argv);
static int cmd_debug(int argc, char **argv);
static int cmd_new(int argc, char **argv);
static int cmd_doctor(int argc, char **argv);
static int cmd_daemon(int argc, char **argv);
static int cmd_build_worker(int argc, char **argv);
static int cmd_pkg(int argc, char **argv);
static int cmd_lsp(int argc, char **argv);
static int cmd_lint(int argc, char **argv);
static int cmd_doc(int argc, char **argv);
static int cmd_bench(int argc, char **argv);

/* The command table is the single dispatch and help
   surface: every command names its handler, its usage
   lines, and its help text here, so an unknown command,
   a per-command --help, and the full usage listing can
   never disagree about which commands exist. Usage
   continuation lines carry their own indentation; the
   first line is printed after "usage: " for one command
   and after seven spaces in the full listing. */
typedef struct {
    const char *name;
    const char *usage;
    const char *help;
    CommandFn run;
} Command;

static const Command COMMANDS[] = {
    {"run", "freya run [--no-jit] <file.frey> [args...]",
     "Type-check, compile, and execute main in the entry\n"
     "module. Arguments after the file are the program's\n"
     "args(), including arguments starting with '-'; so\n"
     "'freya run file.frey --help' passes --help to the\n"
     "program, while 'freya run --help' prints this help.\n"
     "--no-jit, immediately after 'run', disables the\n"
     "baseline JIT and runs on the bytecode VM.",
     cmd_run},
    {"check", "freya check <file.frey>",
     "Parse and type-check the whole program, including\n"
     "every imported module, and run nothing. Test blocks\n"
     "are not type-checked by check.",
     cmd_check},
    {"disasm", "freya disasm [--ir] <file.frey>",
     "Type-check and compile the program, then print the\n"
     "bytecode listing to stdout. With --ir, print the\n"
     "typed intermediate representation instead.",
     cmd_disasm},
    {"build",
     "freya build [target] [--file <build.frey>]\n"
     "                  [--backend cmake|bazel|native]\n"
     "                  [--out-dir <dir>] "
     "[--profile debug|release]\n"
     "                  [--configure] [--build] [--explain]\n"
     "                  [--jobs <jobs>|-j <jobs>]\n"
     "                  [--hermetic|--no-hermetic]\n"
     "                  [--cache-dir <dir>]\n"
     "                  [--daemon|--no-daemon]\n"
     "                  [--daemon-idle-seconds <seconds>]\n"
     "                  [--remote-cache <url>]\n"
     "                  [--remote-cache-auth-env <name>]\n"
     "                  [--remote-worker <host:port>]\n"
     "                  [--remote-worker-auth-env <name>]\n"
     "                  [--no-remote-worker]\n"
     "       freya build --target cpp <file.frey>\n"
     "                  [--backend cmake|bazel|native]\n"
     "                  [--out-dir <dir>] "
     "[--profile debug|release]\n"
     "                  [--name <name>] "
     "[--kind binary|library]\n"
     "                  [--configure] [--build]\n"
     "                  [--generator <name>] [--explain]\n"
     "                  [--jobs <jobs>|-j <jobs>]\n"
     "                  [--generate-only]\n"
     "                  [--hermetic|--no-hermetic]\n"
     "                  [--cache-dir <dir>]\n"
     "                  [--toolchain gnu|msvc]\n"
     "                  [--cxx <program>] [--ar <program>]\n"
     "                  [--target-triple <triple>]\n"
     "                  [--sysroot <path>]\n"
     "                  [--remote-cache <url>]\n"
     "                  [--remote-cache-auth-env <name>]\n"
     "                  [--remote-worker <host:port>]\n"
     "                  [--remote-worker-auth-env <name>]\n"
     "                  [--no-remote-worker]\n"
     "       freya build --target cpp <file.frey> "
     "--single-file\n"
     "                  [-o <output.cpp>]",
     "Build the declared build.frey graph, or with\n"
     "--target cpp generate and build one entry module\n"
     "as C++20. Value options take '--name value' or\n"
     "'--name=value': --target, --backend, --out-dir,\n"
     "--profile, --name, --generator, --file, --kind,\n"
     "--toolchain, --cxx, --ar, --target-triple,\n"
     "--sysroot, --jobs (1..1024), --remote-cache,\n"
     "--remote-cache-auth-env, --cache-dir,\n"
     "--daemon-idle-seconds (1..86400), --remote-worker,\n"
     "and --remote-worker-auth-env. Flags: -o <output>,\n"
     "-j <jobs>, --single-file, --configure, --build,\n"
     "--explain, --daemon, --no-daemon, --generate-only,\n"
     "--hermetic, --no-hermetic, and --no-remote-worker.\n"
     "An option that does not apply to the chosen form\n"
     "is an error, never silently ignored.",
     cmd_build},
    {"test",
     "freya test [--no-jit] [--list] [--nocapture]\n"
     "                  [--filter <text>] [path ...]",
     "Discover and run native test blocks. A path names\n"
     "a .frey file or a directory searched recursively\n"
     "for *_test.frey files; with no path, the declared\n"
     "build.frey test targets run, or the current\n"
     "directory is searched when there is no build.frey.\n"
     "--filter <text> (or --filter=<text>) selects tests\n"
     "whose path::name contains the text, --list lists\n"
     "without running, --nocapture streams test stdout,\n"
     "--no-jit runs on the bytecode VM only, and '--'\n"
     "ends option parsing.",
     cmd_test},
    {"fmt", "freya fmt [--check] <file.frey> [file.frey ...]",
     "Format each file into the canonical layout, in\n"
     "place. With --check, write nothing, name each\n"
     "unformatted file on stdout, and exit 1 when any\n"
     "file is not formatted.",
     cmd_fmt},
    {"repl", "freya repl",
     "Run an interactive session. Declarations and\n"
     "bindings persist across inputs, a bare expression\n"
     "prints its value, and a multiline block continues\n"
     "until its end. Takes no arguments.",
     cmd_repl},
    {"debug", "freya debug <file.frey>",
     "Run the program on the bytecode VM under a\n"
     "pdb-style command loop (break, step, next,\n"
     "continue, locals, print, quit), with the JIT\n"
     "disabled so every source line is observable.",
     cmd_debug},
    {"new", "freya new [name]",
     "Scaffold the standard project shape: in ./<name>\n"
     "when a name is given, otherwise in the current\n"
     "directory as package 'app'. Refuses a name or\n"
     "directory that already holds a project.",
     cmd_new},
    {"doctor", "freya doctor",
     "Probe this install before a build needs it: the\n"
     "standard library resolution first, then the C++\n"
     "compiler, archiver, CMake, and Bazel (optional).\n"
     "The report is on stdout; the exit status is 1\n"
     "when a required check fails, including a standard\n"
     "library that cannot be found. Takes no arguments.",
     cmd_doctor},
    {"daemon", "freya daemon <stop|status> [--file <build.frey>]",
     "Report or end the per-project build daemon.\n"
     "--file names the build file (default build.frey);\n"
     "--file=<path> is also accepted. The status answer\n"
     "is printed on stdout: 'status' exits 0 when a\n"
     "daemon is running and 1 when none is; 'stop'\n"
     "exits 0, including when none was running.",
     cmd_daemon},
    {"build-worker",
     "freya build-worker --listen <host:port> "
     "[--auth-env <name>]",
     "Serve remote build actions on the named address.\n"
     "--auth-env names an environment variable holding\n"
     "the shared auth token; listening beyond loopback\n"
     "without one is refused.",
     cmd_build_worker},
    {"pkg",
     "freya pkg add <name> [--path <dir> | --git <url>\n"
     "                  [--tag <tag> | --rev <rev>]\n"
     "                  [--subdir <dir>] | <constraint>]\n"
     "       freya pkg install",
     "Manage package dependencies declared in deps.frey.\n"
     "'add' records one dependency (a path, a git\n"
     "source, or a registry constraint, '*' by default)\n"
     "and installs it; 'install' resolves and installs\n"
     "every declared dependency and writes freya.lock.\n"
     "'install' takes no further arguments.",
     cmd_pkg},
    {"lsp", "freya lsp",
     "Run FreyaLSP, the Language Server Protocol server,\n"
     "on stdio. Takes no arguments; editors usually\n"
     "launch the standalone freya-lsp binary instead.",
     cmd_lsp},
    {"lint", "freya lint <file.frey> [file.frey ...]",
     "Report checker diagnostics for each file, plus\n"
     "style warnings for trailing whitespace and lines\n"
     "over 100 columns. Exit 1 when any file has a\n"
     "diagnostic or a warning.",
     cmd_lint},
    {"doc", "freya doc <file.frey>",
     "Print a Markdown API reference for one file to\n"
     "stdout: its public declarations with their\n"
     "preceding // comments. A syntactically invalid\n"
     "file is refused and no page is emitted.",
     cmd_doc},
    {"bench", "freya bench [--runs <count>] <file.frey>",
     "Run main repeatedly in this process (5 runs by\n"
     "default; --runs takes 1..100000, as '--runs N' or\n"
     "'--runs=N') and report the mean wall time per\n"
     "run. The file is loaded, checked, and compiled once\n"
     "before timing; each run executes on a fresh VM, so\n"
     "JIT compilation inside the run is timed and process\n"
     "startup and front-end cost are not. The program's\n"
     "own stdout is unchanged; the\n"
     "bench summary goes to stderr so it cannot pollute\n"
     "the measured program's output.",
     cmd_bench},
};

static const Command *find_command(const char *name) {
    size_t i;
    for (i = 0; i < sizeof COMMANDS / sizeof COMMANDS[0];
         i++) {
        if (strcmp(name, COMMANDS[i].name) == 0) {
            return &COMMANDS[i];
        }
    }
    return NULL;
}

void freya_cli_print_usage(FILE *out) {
    size_t i;
    for (i = 0; i < sizeof COMMANDS / sizeof COMMANDS[0];
         i++) {
        fprintf(out, "%s%s\n",
                i == 0 ? "usage: " : "       ",
                COMMANDS[i].usage);
    }
    fputs("       freya <command> --help\n"
          "       freya --help\n"
          "       freya --version\n",
          out);
}

void freya_cli_print_command_usage(FILE *out,
                                   const char *name) {
    const Command *command = find_command(name);
    if (command == NULL) {
        freya_cli_print_usage(out);
        return;
    }
    fprintf(out, "usage: %s\n", command->usage);
}

void freya_cli_print_command_help(FILE *out,
                                  const char *name) {
    const Command *command = find_command(name);
    if (command == NULL) {
        freya_cli_print_usage(out);
        return;
    }
    fprintf(out, "usage: %s\n\n%s\n", command->usage,
            command->help);
}

static int is_help_arg(const char *arg) {
    return strcmp(arg, "--help") == 0 ||
           strcmp(arg, "-h") == 0;
}

/* Levenshtein distance, bounded: a name longer than the
   cap is never a suggestion candidate or input. */
static int edit_distance(const char *a, const char *b) {
    size_t la = strlen(a);
    size_t lb = strlen(b);
    int prev[65];
    int cur[65];
    size_t i;
    size_t j;
    if (la > 64 || lb > 64) {
        return 1000;
    }
    for (j = 0; j <= lb; j++) {
        prev[j] = (int)j;
    }
    for (i = 1; i <= la; i++) {
        cur[0] = (int)i;
        for (j = 1; j <= lb; j++) {
            int cost = a[i - 1] == b[j - 1] ? 0 : 1;
            int best = prev[j] + 1;
            if (cur[j - 1] + 1 < best) {
                best = cur[j - 1] + 1;
            }
            if (prev[j - 1] + cost < best) {
                best = prev[j - 1] + cost;
            }
            cur[j] = best;
        }
        memcpy(prev, cur, (lb + 1) * sizeof prev[0]);
    }
    return prev[lb];
}

/* The closest candidate to input, or NULL. A suggestion
   must differ from the input and lie within the same
   bound the checker uses: distance below min(len, 3). */
static const char *suggest_from(
    const char *input, const char *const *candidates,
    size_t count) {
    size_t length = strlen(input);
    size_t threshold = length < 3 ? length : 3;
    const char *best = NULL;
    int best_distance = 1000;
    size_t i;
    if (threshold == 0) {
        return NULL;
    }
    for (i = 0; i < count; i++) {
        int distance;
        if (strcmp(input, candidates[i]) == 0) {
            continue;
        }
        distance = edit_distance(input, candidates[i]);
        if (distance > 0 &&
            (size_t)distance < threshold &&
            distance < best_distance) {
            best = candidates[i];
            best_distance = distance;
        }
    }
    return best;
}

static const char *suggest_command(const char *input) {
    const char *names[sizeof COMMANDS /
                      sizeof COMMANDS[0]];
    size_t i;
    for (i = 0; i < sizeof COMMANDS / sizeof COMMANDS[0];
         i++) {
        names[i] = COMMANDS[i].name;
    }
    return suggest_from(input, names,
                        sizeof COMMANDS /
                            sizeof COMMANDS[0]);
}

/* One command-specific usage error: the error line, then
   only that command's usage, on stderr, status 2. */
static int usage_error(const char *name, const char *format,
                       ...) {
    va_list args;
    fprintf(stderr, "freya %s: error[E1902]: ", name);
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
    fputc('\n', stderr);
    freya_cli_print_command_usage(stderr, name);
    return 2;
}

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
        freya_diag_cannot_read(stderr, "freya", path);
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

/* Executes one already-compiled program on a fresh VM:
   fresh stack, frames, RNG seed, and JIT state (eager main
   and hot functions compile again inside the run), sharing
   only the compiled program and its constant pool with any
   previous execution. Runtime diagnostics from this run
   print from printed_diags onward. */
static int execute_compiled(const char *path, FreyaArena *arena,
                            FreyaCompiledProgram *compiled,
                            FreyaDiagList *diags,
                            size_t printed_diags) {
    FreyaVmOptions options;
    int status;
    memset(&options, 0, sizeof options);
    options.jit_enabled = jit_enabled;
    options.jit_threshold = FREYA_JIT_DEFAULT_THRESHOLD;
    options.program_args = program_args;
    options.program_arg_count = program_arg_count;
    options.jit = jit_enabled ? freya_jit_interface() : NULL;
    status = freya_vm_run_with_options(arena, compiled, diags,
                                       stdout, options, NULL);
    if (freya_diag_has_errors(diags)) {
        freya_diag_print_from(diags, path, stderr, printed_diags);
        status = 1;
    }
    return status;
}

/* Loads, checks, and compiles once. On success the caller
   owns arena and *compiled_out and diags holds the
   front-end diagnostics already printed (warnings);
   *printed_diags_out is where runtime diagnostics start. */
static int load_and_compile(const char *path, FreyaArena **arena_out,
                            FreyaCompiledProgram **compiled_out,
                            FreyaDiagList *diags,
                            size_t *printed_diags_out) {
    FreyaArena *arena = NULL;
    FreyaProgram program;
    FreyaCompiledProgram *compiled;
    size_t printed_diags;
    int status =
        freya_cli_load_program_diags(path, &arena, &program, diags);
    if (status != 0) {
        return status;
    }
    printed_diags = diags->items.count;
    compiled = freya_compile(arena, &program, diags);
    if (compiled == NULL) {
        freya_diag_print_from(diags, path, stderr, printed_diags);
        freya_arena_free(arena);
        return 1;
    }
    *arena_out = arena;
    *compiled_out = compiled;
    *printed_diags_out = printed_diags;
    return 0;
}

static int run_command(const char *path) {
    FreyaArena *arena = NULL;
    FreyaCompiledProgram *compiled = NULL;
    FreyaDiagList diags;
    size_t printed_diags = 0;
    int status = load_and_compile(path, &arena, &compiled, &diags,
                                  &printed_diags);
    if (status != 0) {
        return status;
    }
    status = execute_compiled(path, arena, compiled, &diags,
                              printed_diags);
    freya_compiled_program_free(compiled);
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
        } else if (!only_paths && is_help_arg(arg)) {
            freya_cli_print_command_help(stdout, "test");
            free(paths);
            return 0;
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
                freya_cli_print_command_usage(stderr, "test");
                free(paths);
                return 2;
            }
            options.filter = argv[++i];
        } else if (!only_paths &&
                   strncmp(arg, "--filter=", 9) == 0) {
            options.filter = arg + 9;
        } else if (!only_paths && arg[0] == '-' && arg[1] != '\0') {
            fprintf(stderr, "freya test: error[E1902]: unknown option '%s'\n", arg);
            freya_cli_print_command_usage(stderr, "test");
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

/* Command wrappers: each validates its own argument
   shape and reports a usage error naming the command,
   so a fixed-arity command given an extra argument is
   never misreported as an unknown command. */

static int cmd_run(int argc, char **argv) {
    int at = 2;
    jit_enabled = 1;
    if (at < argc && strcmp(argv[at], "--no-jit") == 0) {
        jit_enabled = 0;
        at++;
    }
    if (at >= argc) {
        return usage_error("run", "expected a file");
    }
    if (argv[at][0] == '-' && argv[at][1] != '\0') {
        return usage_error("run", "unknown option '%s'",
                           argv[at]);
    }
    program_args = (const char *const *)(argv + at + 1);
    program_arg_count = (size_t)(argc - at - 1);
    return run_command(argv[at]);
}

static int cmd_check(int argc, char **argv) {
    if (argc < 3) {
        return usage_error("check", "expected a file");
    }
    if (argc > 3) {
        return usage_error("check",
                           "unexpected argument '%s'",
                           argv[3]);
    }
    if (argv[2][0] == '-' && argv[2][1] != '\0') {
        return usage_error("check", "unknown option '%s'",
                           argv[2]);
    }
    return check_command(argv[2]);
}

static int cmd_disasm(int argc, char **argv) {
    int at = 2;
    int ir = 0;
    if (at < argc && strcmp(argv[at], "--ir") == 0) {
        ir = 1;
        at++;
    }
    if (at >= argc) {
        return usage_error("disasm", "expected a file");
    }
    if (at + 1 < argc) {
        return usage_error("disasm",
                           "unexpected argument '%s'",
                           argv[at + 1]);
    }
    if (argv[at][0] == '-' && argv[at][1] != '\0') {
        return usage_error("disasm", "unknown option '%s'",
                           argv[at]);
    }
    return ir ? disasm_ir_command(argv[at])
              : disasm_command(argv[at]);
}

static int cmd_build(int argc, char **argv) {
    return freya_build_command(argc, argv);
}

static int cmd_test(int argc, char **argv) {
    return test_command(argc, argv);
}

static int cmd_fmt(int argc, char **argv) {
    return freya_fmt_command(argc, argv, stdout, stderr);
}

static int cmd_repl(int argc, char **argv) {
    if (argc != 2) {
        return usage_error(
            "repl",
            "unexpected argument '%s'; 'repl' takes no "
            "arguments",
            argv[2]);
    }
    return freya_repl_command(stdin, stdout, stderr);
}

static int cmd_debug(int argc, char **argv) {
    if (argc < 3) {
        return usage_error("debug", "expected a file");
    }
    if (argc > 3) {
        return usage_error("debug",
                           "unexpected argument '%s'",
                           argv[3]);
    }
    if (argv[2][0] == '-' && argv[2][1] != '\0') {
        return usage_error("debug", "unknown option '%s'",
                           argv[2]);
    }
    return freya_debug_command(argv[2], stdin, stdout,
                               stderr);
}

static int cmd_new(int argc, char **argv) {
    return freya_new_command(argc, argv, stdout, stderr);
}

static int cmd_doctor(int argc, char **argv) {
    return freya_doctor_command(argc, argv, stdout,
                                stderr);
}

static int cmd_daemon(int argc, char **argv) {
    return freya_daemon_command(argc, argv);
}

static int cmd_build_worker(int argc, char **argv) {
    return freya_build_worker_command(argc, argv);
}

static int cmd_pkg(int argc, char **argv) {
    return freya_pkg_command(argc, argv, stdout, stderr);
}

static int cmd_lsp(int argc, char **argv) {
    if (argc != 2) {
        return usage_error(
            "lsp",
            "unexpected argument '%s'; 'lsp' takes no "
            "arguments",
            argv[2]);
    }
    return freya_lsp_command(stdin, stdout, stderr);
}

static int cmd_lint(int argc, char **argv) {
    return freya_lint_command(argc, argv, stdout, stderr);
}

static int cmd_doc(int argc, char **argv) {
    return freya_doc_command(argc, argv, stdout, stderr);
}

static int cmd_bench(int argc, char **argv) {
    int runs = 5;
    const char *path = NULL;
    int i;
    int r;
    struct timespec start;
    struct timespec finish;
    double elapsed;
    for (i = 2; i < argc; i++) {
        const char *arg = argv[i];
        const char *value = NULL;
        if (path == NULL && is_help_arg(arg)) {
            freya_cli_print_command_help(stdout, "bench");
            return 0;
        }
        if (path == NULL &&
            (strcmp(arg, "--runs") == 0 ||
             strncmp(arg, "--runs=", 7) == 0)) {
            if (arg[6] == '=') {
                value = arg + 7;
            } else if (i + 1 < argc) {
                value = argv[++i];
            } else {
                return usage_error(
                    "bench", "--runs expects a value");
            }
            {
                char *end = NULL;
                long parsed = strtol(value, &end, 10);
                if (end == value || *end != '\0' ||
                    parsed < 1 || parsed > 100000) {
                    return usage_error(
                        "bench",
                        "--runs expects an integer in "
                        "1..100000, found '%s'",
                        value);
                }
                runs = (int)parsed;
            }
        } else if (path == NULL && arg[0] == '-' &&
                   arg[1] != '\0') {
            return usage_error("bench",
                               "unknown option '%s'", arg);
        } else if (path == NULL) {
            path = arg;
        } else {
            return usage_error(
                "bench", "unexpected argument '%s'", arg);
        }
    }
    if (path == NULL) {
        return usage_error("bench", "expected a file");
    }
    jit_enabled = 1;
    program_args = NULL;
    program_arg_count = 0;
    {
        /* The front end runs once, before the clock: load,
           check, macro/comptime expansion, and bytecode
           compilation are excluded from the measurement, as
           the documentation claims. Each timed run executes
           the same compiled program on a fresh VM, so JIT
           compilation of eager main and hot functions is
           inside the timing, exactly as in one freya run
           process minus startup and the front end. */
        FreyaArena *arena = NULL;
        FreyaCompiledProgram *compiled = NULL;
        FreyaDiagList diags;
        FreyaDiagMark mark;
        size_t printed_diags = 0;
        int status = load_and_compile(path, &arena, &compiled,
                                      &diags, &printed_diags);
        if (status != 0) {
            return status;
        }
        mark = freya_diag_mark(&diags);
        timespec_get(&start, TIME_UTC);
        for (r = 0; r < runs; r++) {
            status = execute_compiled(path, arena, compiled,
                                      &diags, printed_diags);
            if (status != 0) {
                freya_compiled_program_free(compiled);
                freya_arena_free(arena);
                return status;
            }
            /* Runtime warnings from a successful run are not
               reported (a fresh freya run would print only
               front-end warnings); roll them back so 100000
               runs cannot grow the list without bound. */
            freya_diag_rollback(arena, &diags, mark);
        }
        timespec_get(&finish, TIME_UTC);
        freya_compiled_program_free(compiled);
        freya_arena_free(arena);
    }
    elapsed = (double)(finish.tv_sec - start.tv_sec) +
              (double)(finish.tv_nsec - start.tv_nsec) / 1e9;
    /* The summary is a diagnostic about the runs, not
       program output: stderr keeps the measured
       program's stdout clean. */
    fprintf(stderr, "bench: %d runs, %.3f ms per run\n",
            runs, elapsed * 1000.0 / runs);
    return 0;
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
    const Command *command;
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
    jit_enabled = 1;
    program_args = NULL;
    program_arg_count = 0;
    if (argc < 2) {
        fputs("freya: error[E1902]: expected a command\n",
              stderr);
        freya_cli_print_usage(stderr);
        return 2;
    }
    if (is_help_arg(argv[1]) ||
        strcmp(argv[1], "--version") == 0) {
        if (argc > 2) {
            fprintf(stderr,
                    "freya: error[E1902]: '%s' takes no "
                    "arguments\n",
                    argv[1]);
            freya_cli_print_usage(stderr);
            return 2;
        }
        if (is_help_arg(argv[1])) {
            freya_cli_print_usage(stdout);
        } else {
            puts("freya " FREYA_STRINGIFY(FREYA_VERSION));
        }
        return 0;
    }
    if (argv[1][0] == '-') {
        static const char *const options[] = {"--help",
                                              "--version"};
        const char *suggestion =
            suggest_from(argv[1], options, 2);
        if (suggestion != NULL) {
            fprintf(stderr,
                    "freya: error[E1902]: unknown option "
                    "'%s'; did you mean '%s'?\n",
                    argv[1], suggestion);
        } else {
            fprintf(stderr,
                    "freya: error[E1902]: unknown option "
                    "'%s'\n",
                    argv[1]);
        }
        freya_cli_print_usage(stderr);
        return 2;
    }
    command = find_command(argv[1]);
    if (command == NULL) {
        const char *suggestion = suggest_command(argv[1]);
        if (suggestion != NULL) {
            fprintf(stderr,
                    "freya: error[E1902]: unknown command "
                    "'%s'; did you mean '%s'?\n",
                    argv[1], suggestion);
        } else {
            fprintf(stderr,
                    "freya: error[E1902]: unknown command "
                    "'%s'\n",
                    argv[1]);
        }
        freya_cli_print_usage(stderr);
        return 2;
    }
    /* Per-command help. The first argument after the
       command is help for every command; the option
       forms that precede a file or subcommand accept it
       there too. Later positions belong to the command:
       'run file --help' is a program argument, and the
       build/test/fmt/bench parsers recognize --help in
       their own option positions. */
    {
        int any_help = 0;
        int i;
        if (strcmp(argv[1], "fmt") == 0 ||
            strcmp(argv[1], "lint") == 0 ||
            strcmp(argv[1], "doc") == 0) {
            for (i = 2; i < argc; i++) {
                if (is_help_arg(argv[i])) {
                    any_help = 1;
                }
            }
        }
        if (any_help) {
            freya_cli_print_command_help(stdout,
                                         command->name);
            return 0;
        }
    }
    if ((argc >= 3 && is_help_arg(argv[2])) ||
        (argc >= 4 && is_help_arg(argv[3]) &&
         ((strcmp(argv[1], "run") == 0 &&
           strcmp(argv[2], "--no-jit") == 0) ||
          (strcmp(argv[1], "disasm") == 0 &&
           strcmp(argv[2], "--ir") == 0) ||
          (strcmp(argv[1], "pkg") == 0 &&
           (strcmp(argv[2], "add") == 0 ||
            strcmp(argv[2], "install") == 0)) ||
          (strcmp(argv[1], "daemon") == 0 &&
           (strcmp(argv[2], "stop") == 0 ||
            strcmp(argv[2], "status") == 0))))) {
        freya_cli_print_command_help(stdout, command->name);
        return 0;
    }
    return command->run(argc, argv);
}

#if !defined(FREYA_SHARED_CLI)
int main(int argc, char **argv) {
    return freya_cli_main(argc, argv);
}
#endif
