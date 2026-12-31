#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <io.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "unity.h"

/* In-process CLI tests. The end-to-end suite drives the
   shipped binary as a subprocess, which coverage and the
   sanitizers cannot see; this test links the same CLI
   library the Windows launcher loads (freya_cli, built
   with FREYA_SHARED_CLI so it exports freya_cli_main
   without a main of its own) and calls the entry point
   directly, capturing the standard streams at the file
   descriptor level. Assertions pin the CLI contract:
   exit statuses (0 success, 1 program error, 2 usage or
   file error), exact program output, the files a command
   writes, and the diagnostic code of every refused
   option combination. A command that silently accepts a
   bad combination, writes the wrong file, or reports the
   wrong status fails here. */

int freya_cli_main(int argc, char **argv);

void setUp(void) {}
void tearDown(void) {}

#if defined(_WIN32)
#define cli_dup _dup
#define cli_dup2 _dup2
#define cli_close _close
#define cli_fileno _fileno
#define cli_mkdir(path) _mkdir(path)
#define cli_rmdir _rmdir
#define cli_chdir _chdir
#define cli_getcwd _getcwd
#else
#define cli_dup dup
#define cli_dup2 dup2
#define cli_close close
#define cli_fileno fileno
#define cli_mkdir(path) mkdir(path, 0777)
#define cli_rmdir rmdir
#define cli_chdir chdir
#define cli_getcwd getcwd
#endif

typedef struct {
    int status;
    char out[65536];
    char err[65536];
} CliResult;

static void read_stream(FILE *file, char *buffer, size_t capacity) {
    size_t got;
    fflush(file);
    rewind(file);
    got = fread(buffer, 1, capacity - 1, file);
    buffer[got] = '\0';
}

/* Runs freya_cli_main with argv (NULL-terminated, argv[0]
   included) and stdin_text on standard input, capturing
   both output streams. The descriptors are restored
   before returning, so Unity reporting is unaffected. */
static CliResult run_cli(char *const argv[],
                         const char *stdin_text) {
    CliResult result;
    FILE *in = tmpfile();
    FILE *out = tmpfile();
    FILE *err = tmpfile();
    int saved_in;
    int saved_out;
    int saved_err;
    int argc = 0;
    memset(&result, 0, sizeof result);
    TEST_ASSERT_NOT_NULL(in);
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(err);
    if (stdin_text != NULL) {
        fputs(stdin_text, in);
    }
    rewind(in);
    while (argv[argc] != NULL) {
        argc++;
    }
    fflush(stdout);
    fflush(stderr);
    saved_in = cli_dup(cli_fileno(stdin));
    saved_out = cli_dup(cli_fileno(stdout));
    saved_err = cli_dup(cli_fileno(stderr));
    TEST_ASSERT_TRUE(saved_in >= 0 && saved_out >= 0 &&
                     saved_err >= 0);
    TEST_ASSERT_TRUE(cli_dup2(cli_fileno(in),
                              cli_fileno(stdin)) >= 0);
    TEST_ASSERT_TRUE(cli_dup2(cli_fileno(out),
                              cli_fileno(stdout)) >= 0);
    TEST_ASSERT_TRUE(cli_dup2(cli_fileno(err),
                              cli_fileno(stderr)) >= 0);
    /* A previous capture may have left the stdin stream
       at end of file; the descriptor swap alone does not
       clear that state. */
    clearerr(stdin);
    /* The CLI reads argv and never writes through it. */
    result.status = freya_cli_main(argc, (char **)argv);
    fflush(stdout);
    fflush(stderr);
    TEST_ASSERT_TRUE(cli_dup2(saved_in, cli_fileno(stdin)) >= 0);
    TEST_ASSERT_TRUE(cli_dup2(saved_out,
                              cli_fileno(stdout)) >= 0);
    TEST_ASSERT_TRUE(cli_dup2(saved_err,
                              cli_fileno(stderr)) >= 0);
    cli_close(saved_in);
    cli_close(saved_out);
    cli_close(saved_err);
    read_stream(out, result.out, sizeof result.out);
    read_stream(err, result.err, sizeof result.err);
    fclose(in);
    fclose(out);
    fclose(err);
    return result;
}

static void write_fixture(const char *path, const char *text) {
    FILE *file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL_MESSAGE(file, path);
    TEST_ASSERT_TRUE(fputs(text, file) >= 0);
    TEST_ASSERT_EQUAL_INT(0, fclose(file));
}

static int file_exists(const char *path) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return 0;
    }
    fclose(file);
    return 1;
}

static void read_fixture(const char *path, char *buffer,
                         size_t capacity) {
    FILE *file = fopen(path, "rb");
    size_t got;
    TEST_ASSERT_NOT_NULL_MESSAGE(file, path);
    got = fread(buffer, 1, capacity - 1, file);
    buffer[got] = '\0';
    fclose(file);
}

static void expect_cli(char *const argv[], int status,
                       const char *out_part,
                       const char *err_part) {
    CliResult result = run_cli(argv, NULL);
    TEST_ASSERT_EQUAL_INT_MESSAGE(status, result.status,
                                  result.err);
    if (out_part != NULL) {
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.out, out_part), result.out);
    }
    if (err_part != NULL) {
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.err, err_part), result.err);
    }
}

static const char *HELLO =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tprint(\"hello, cli\")\n"
    "END FUNCTION main\n";

static void test_help_version_and_usage_errors(void) {
    CliResult result;
    {
        char *argv[] = {(char *)"freya", (char *)"--help", NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.out, "usage: freya run"));
        TEST_ASSERT_NULL(strstr(result.out, "freya daemon"));
        TEST_ASSERT_NOT_NULL(strstr(result.out, "freya build [target]"));
        TEST_ASSERT_NOT_NULL(strstr(result.out, "freya pkg"));
        TEST_ASSERT_EQUAL_STRING("", result.err);
    }
    {
        char *argv[] = {(char *)"freya", (char *)"-h", NULL};
        expect_cli(argv, 0, "usage: freya", NULL);
    }
    {
        char *argv[] = {(char *)"freya", (char *)"--version",
                        NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_TRUE(strncmp(result.out, "freya ", 6) == 0);
        /* A dotted version, not a placeholder. */
        TEST_ASSERT_NOT_NULL(strchr(result.out, '.'));
    }
    {
        char *argv[] = {(char *)"freya", NULL};
        expect_cli(argv, 2, NULL, "usage: freya");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"frobnicate",
                        (char *)"x.frey", NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1902]: unknown command 'frobnicate'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"check", NULL};
        expect_cli(argv, 2, NULL, "usage: freya");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"check",
                        (char *)"a.frey", (char *)"b.frey", NULL};
        expect_cli(argv, 2, NULL, "usage: freya");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"--version",
                        (char *)"extra", NULL};
        expect_cli(argv, 2, NULL, "usage: freya");
    }
}

static void test_run_check_disasm_bench(void) {
    const char *path = "test_cli_hello.frey";
    CliResult result;
    write_fixture(path, HELLO);
    {
        char *argv[] = {(char *)"freya", (char *)"run",
                        (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_EQUAL_STRING("hello, cli\n", result.out);
        TEST_ASSERT_EQUAL_STRING("", result.err);
    }
    {
        char *argv[] = {(char *)"freya", (char *)"run",
                        (char *)"--no-jit", (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_EQUAL_STRING("hello, cli\n", result.out);
    }
    {
        char *argv[] = {(char *)"freya", (char *)"check",
                        (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_EQUAL_STRING("", result.out);
    }
    {
        char *argv[] = {(char *)"freya", (char *)"disasm",
                        (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.out, "main"));
    }
    {
        char *argv[] = {(char *)"freya", (char *)"disasm",
                        (char *)"--ir", (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_TRUE(result.out[0] != '\0');
        TEST_ASSERT_NOT_NULL(strstr(result.out, "main"));
    }
    {
        char *argv[] = {(char *)"freya", (char *)"bench",
                        (char *)"--runs", (char *)"3",
                        (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        /* The measured program owns stdout; the bench
           summary is a diagnostic and goes to stderr. */
        TEST_ASSERT_EQUAL_STRING(
            "hello, cli\nhello, cli\nhello, cli\n",
            result.out);
        TEST_ASSERT_NULL(strstr(result.out, "bench:"));
        TEST_ASSERT_NOT_NULL(
            strstr(result.err, "bench: 3 runs,"));
        TEST_ASSERT_NOT_NULL(strstr(result.err, "ms per run"));
    }
    {
        char *argv[] = {(char *)"freya", (char *)"bench",
                        (char *)"--runs", (char *)"0",
                        (char *)path, NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1902]: --runs expects an "
                   "integer in 1..100000, found '0'");
    }
    remove(path);
    /* Bench compiles once, before timing: a program that
       overwrites its own source with invalid text on the
       first run still completes every run, because no run
       reloads, rechecks, or recompiles the file. Reloading
       per run (the old behavior) failed run two and charged
       front-end cost to every measured run. */
    {
        const char *once_path = "test_cli_bench_once.frey";
        char *argv[] = {(char *)"freya", (char *)"bench",
                        (char *)"--runs", (char *)"3",
                        (char *)once_path, NULL};
        write_fixture(once_path,
                      "FROM std IMPORT fs\n"
                      "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                      "\tIMMUTABLE VALUE VARIABLE written: Result OF integer AND string = fs::write(\"test_cli_bench_once.frey\", \"not freya at all\")\n"
                      "\tprint(written.value_or(-1) GREATER THAN 0)\n"
                      "\tprint(\"bench-once\")\n"
                      "END FUNCTION main\n");
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_EQUAL_STRING(
            "true\nbench-once\n"
            "true\nbench-once\n"
            "true\nbench-once\n",
            result.out);
        TEST_ASSERT_NOT_NULL(
            strstr(result.err, "bench: 3 runs,"));
        remove(once_path);
    }
}

static void test_run_program_args_and_errors(void) {
    const char *path = "test_cli_args.frey";
    CliResult result;
    write_fixture(path,
                  "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                  "\tprint(len(args()))\n"
                  "\tprint(args() AT 0)\n"
                  "\tprint(args() AT 1)\n"
                  "END FUNCTION main\n");
    {
        char *argv[] = {(char *)"freya", (char *)"run",
                        (char *)path, (char *)"alpha",
                        (char *)"beta", NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_EQUAL_STRING("2\nalpha\nbeta\n", result.out);
    }
    remove(path);
    /* A missing entry file is status 2 with E1102, a type
       error and a runtime error are status 1 with the
       diagnostic on stderr and nothing extra on stdout. */
    {
        char *argv[] = {(char *)"freya", (char *)"run",
                        (char *)"test_cli_absent.frey", NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1102]: cannot read "
                   "'test_cli_absent.frey'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"check",
                        (char *)"test_cli_absent.frey", NULL};
        expect_cli(argv, 2, NULL, "error[E1102]");
    }
    write_fixture(path,
                  "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                  "\tIMMUTABLE VALUE VARIABLE x: integer = \"nope\"\n"
                  "\tprint(x)\n"
                  "END FUNCTION main\n");
    {
        char *argv[] = {(char *)"freya", (char *)"run",
                        (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(1, result.status);
        TEST_ASSERT_EQUAL_STRING("", result.out);
        TEST_ASSERT_NOT_NULL(strstr(result.err, "error["));
        TEST_ASSERT_NOT_NULL(strstr(result.err, path));
    }
    write_fixture(path,
                  "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                  "\tprint(1 / 0)\n"
                  "END FUNCTION main\n");
    {
        char *argv[] = {(char *)"freya", (char *)"run",
                        (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(1, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.err, "error["));
    }
    {
        char *argv[] = {(char *)"freya", (char *)"disasm",
                        (char *)path, NULL};
        expect_cli(argv, 0, "main", NULL);
    }
    remove(path);
    /* No main: check refuses, naming the missing entry. */
    write_fixture(path,
                  "PUBLIC FUNCTION f() RETURNS IMMUTABLE VALUE integer:\n"
                  "\tRETURN 1\n"
                  "END FUNCTION f\n");
    {
        char *argv[] = {(char *)"freya", (char *)"check",
                        (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(1, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.err, "main"));
    }
    remove(path);
}

static void test_fmt_command(void) {
    const char *path = "test_cli_fmt.frey";
    char buffer[4096];
    CliResult result;
    write_fixture(path,
                  "PRIVATE FUNCTION main( )RETURNS IMMUTABLE VALUE void:\n"
                  "print( 1 )\n"
                  "END FUNCTION main\n");
    /* --check names the unformatted file, writes nothing. */
    {
        char *argv[] = {(char *)"freya", (char *)"fmt",
                        (char *)"--check", (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(1, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.out, path));
    }
    read_fixture(path, buffer, sizeof buffer);
    TEST_ASSERT_NOT_NULL(strstr(buffer, "main( )"));
    /* Without --check the file is rewritten in place and
       a second --check passes silently. */
    {
        char *argv[] = {(char *)"freya", (char *)"fmt",
                        (char *)path, NULL};
        expect_cli(argv, 0, NULL, NULL);
    }
    read_fixture(path, buffer, sizeof buffer);
    TEST_ASSERT_EQUAL_STRING(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        buffer);
    {
        char *argv[] = {(char *)"freya", (char *)"fmt",
                        (char *)"--check", (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_EQUAL_STRING("", result.out);
    }
    remove(path);
    {
        char *argv[] = {(char *)"freya", (char *)"fmt", NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1902]: expected at least one file");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"fmt",
                        (char *)"--bogus", (char *)"x.frey",
                        NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1902]: unknown option '--bogus'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"fmt",
                        (char *)"test_cli_absent.frey", NULL};
        expect_cli(argv, 2, NULL, "error[E1102]: cannot read");
    }
    /* Unlexable source is a formatting error, status 1,
       and the file is left byte for byte alone. */
    write_fixture(path, "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(\"unterminated)\n"
    	"END FUNCTION main\n");
    {
        char *argv[] = {(char *)"freya", (char *)"fmt",
                        (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(1, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.err, "error["));
    }
    read_fixture(path, buffer, sizeof buffer);
    TEST_ASSERT_NOT_NULL(strstr(buffer, "unterminated"));
    remove(path);
}

static void test_lint_and_doc_commands(void) {
    const char *path = "test_cli_lint.frey";
    CliResult result;
    write_fixture(path, HELLO);
    {
        char *argv[] = {(char *)"freya", (char *)"lint",
                        (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_EQUAL_STRING("", result.out);
    }
    /* Trailing whitespace and an overlong line are each
       located warnings and fail the lint. */
    {
        char long_line[256];
        char source[1024];
        memset(long_line, 'x', 120);
        long_line[120] = '\0';
        snprintf(source, sizeof source,
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:   \n"
                 "\t// %s\n"
                 "\tprint(1)\n"
                 "END FUNCTION main\n",
                 long_line);
        write_fixture(path, source);
    }
    {
        char *argv[] = {(char *)"freya", (char *)"lint",
                        (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(1, result.status);
        TEST_ASSERT_NOT_NULL(strstr(
            result.out, ":1: warning: trailing whitespace"));
        TEST_ASSERT_NOT_NULL(strstr(
            result.out, ":2: warning: line over 100 columns"));
    }
    /* A checker error fails the lint on stderr. */
    write_fixture(path,
                  "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                  "\tIMMUTABLE VALUE VARIABLE x: integer = \"nope\"\n"
                  "\tprint(x)\n"
                  "END FUNCTION main\n");
    {
        char *argv[] = {(char *)"freya", (char *)"lint",
                        (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(1, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.err, "error["));
    }
    remove(path);
    {
        char *argv[] = {(char *)"freya", (char *)"lint", NULL};
        expect_cli(argv, 2, NULL, "usage: freya lint");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"lint",
                        (char *)"test_cli_absent.frey", NULL};
        expect_cli(argv, 2, NULL,
                   "freya lint: error[E1102]: cannot read");
    }
    /* doc renders public declarations with their preceding
       COMMENT blocks and drops private ones. */
    write_fixture(path,
"COMMENT\n"
                  "DESCRIPTION\n"
                  "Adds two numbers.\n"
                  "Exactly.\n"
                  "END DESCRIPTION\n"
                  "END COMMENT\n"
                  "PUBLIC FUNCTION add(IMMUTABLE VALUE left: integer, IMMUTABLE VALUE right: integer) RETURNS IMMUTABLE VALUE integer:\n"
                  "\tRETURN left + right\n"
                  "END FUNCTION add\n"
                  "\n"
                  "PRIVATE FUNCTION helper() RETURNS IMMUTABLE VALUE integer:\n"
                  "\tRETURN 0\n"
                  "END FUNCTION helper\n"
                  "\n"
                  "COMMENT\n"
                  "DESCRIPTION\n"
                  "A point.\n"
                  "END DESCRIPTION\n"
                  "END COMMENT\n"
                  "PUBLIC STRUCTURE Point:\n"
                  "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
                  "END STRUCTURE Point\n");
    {
        char *argv[] = {(char *)"freya", (char *)"doc",
                        (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.out, "# test_cli_"));
        TEST_ASSERT_NOT_NULL(strstr(
            result.out,
            "## `PUBLIC FUNCTION add(IMMUTABLE VALUE left: integer, "
            "IMMUTABLE VALUE right: integer) RETURNS IMMUTABLE VALUE integer:`"));
        TEST_ASSERT_NOT_NULL(
            strstr(result.out, "Adds two numbers."));
        TEST_ASSERT_NOT_NULL(strstr(result.out, "Exactly."));
        TEST_ASSERT_NOT_NULL(
            strstr(result.out, "## `PUBLIC STRUCTURE Point:`"));
        TEST_ASSERT_NOT_NULL(strstr(result.out, "A point."));
        TEST_ASSERT_NULL(strstr(result.out, "helper"));
    }
    remove(path);
    {
        char *argv[] = {(char *)"freya", (char *)"doc", NULL};
        expect_cli(argv, 2, NULL, "usage: freya doc");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"doc",
                        (char *)"test_cli_absent.frey", NULL};
        expect_cli(argv, 2, NULL,
                   "freya doc: error[E1102]: cannot read");
    }
}

static void test_doctor_command(void) {
    CliResult result;
    {
        char *argv[] = {(char *)"freya", (char *)"doctor",
                        (char *)"extra", NULL};
        expect_cli(argv, 2, NULL, "usage: freya doctor");
    }
    /* Doctor prints the resolved paths (standard library,
       package store, registry, language server), no
       toolchain roles, and the final line agrees with the
       exit status. */
    {
        char *argv[] = {(char *)"freya", (char *)"doctor",
                        NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_TRUE(result.status == 0 ||
                         result.status == 1);
        TEST_ASSERT_NOT_NULL(
            strstr(result.out, "standard library:"));
        TEST_ASSERT_NOT_NULL(
            strstr(result.out, "package store:"));
        TEST_ASSERT_NOT_NULL(
            strstr(result.out, "registry:"));
        TEST_ASSERT_NOT_NULL(
            strstr(result.out, "language server:"));
        TEST_ASSERT_NULL(strstr(result.out, "compiler"));
        TEST_ASSERT_NULL(strstr(result.out, "archiver"));
        if (result.status == 0) {
            TEST_ASSERT_NOT_NULL(
                strstr(result.out, "doctor: ready"));
        } else {
            TEST_ASSERT_NOT_NULL(strstr(
                result.out, "required check(s) failed"));
        }
    }
}

static void test_test_command(void) {
    const char *path = "test_cli_suite_test.frey";
    CliResult result;
    write_fixture(path,
                  "PRIVATE FUNCTION double(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
                  "\tRETURN n * 2\n"
                  "END FUNCTION double\n"
                  "TEST \"doubles\":\n"
                  "\tassert_eq(double(21), 42)\n"
                  "END\n"
                  "TEST \"later\" skip:\n"
                  "\tassert_eq(1, 2)\n"
                  "END\n");
    {
        char *argv[] = {(char *)"freya", (char *)"test",
                        (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.out, "::doubles"));
        TEST_ASSERT_NOT_NULL(strstr(result.out, "ok"));
        TEST_ASSERT_NOT_NULL(strstr(result.out, "skipped"));
        TEST_ASSERT_NOT_NULL(
            strstr(result.out, "1 passed, 0 failed, 1 skipped"));
    }
    {
        char *argv[] = {(char *)"freya", (char *)"test",
                        (char *)"--list", (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.out, "::doubles\n"));
        TEST_ASSERT_NOT_NULL(
            strstr(result.out, "::later (skipped)"));
    }
    {
        char *argv[] = {(char *)"freya", (char *)"test",
                        (char *)"--filter", (char *)"doubles",
                        (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.out, "1 passed"));
        TEST_ASSERT_NOT_NULL(strstr(result.out, "filtered out"));
    }
    {
        char *argv[] = {(char *)"freya", (char *)"test",
                        (char *)"--filter=nomatch",
                        (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(1, result.status);
        TEST_ASSERT_NOT_NULL(
            strstr(result.err, "no tests matched the filter"));
    }
    {
        char *argv[] = {(char *)"freya", (char *)"test",
                        (char *)"--no-jit", (char *)"--nocapture",
                        (char *)"--", (char *)path, NULL};
        expect_cli(argv, 0, "1 passed", NULL);
    }
    remove(path);
    {
        char *argv[] = {(char *)"freya", (char *)"test",
                        (char *)"--filter", NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1902]: --filter expects a value");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"test",
                        (char *)"--bogus", NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1902]: unknown option '--bogus'");
    }
    /* A failing test is status 1 and names the assertion. */
    write_fixture(path,
                  "TEST \"fails\":\n"
                  "\tassert_eq(2 + 2, 5, \"math\")\n"
                  "END\n");
    {
        char *argv[] = {(char *)"freya", (char *)"test",
                        (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(1, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.out, "FAILED"));
        TEST_ASSERT_NOT_NULL(strstr(
            result.out,
            "assert_eq failed: expected 5, got 4: math"));
    }
    remove(path);
}

static void test_repl_debug_lsp_dispatch(void) {
    CliResult result;
    {
        char *argv[] = {(char *)"freya", (char *)"repl", NULL};
        result = run_cli(argv, "IMMUTABLE VALUE VARIABLE x: integer = 40\n"
        	"x + 2\n");
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.out, "42\n"));
    }
    write_fixture("test_cli_debug.frey", HELLO);
    {
        char *argv[] = {(char *)"freya", (char *)"debug",
                        (char *)"test_cli_debug.frey", NULL};
        result = run_cli(argv, "continue\n");
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.out, "hello, cli"));
    }
    remove("test_cli_debug.frey");
    /* The language server over the CLI dispatch: initialize
       and shutdown, then end of stream (the exit
       notification ends the process by design and belongs
       to the subprocess harness). */
    {
        const char *init =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":"
            "\"initialize\",\"params\":{\"capabilities\":{}}}";
        const char *shutdown =
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":"
            "\"shutdown\"}";
        char input[1024];
        char *argv[] = {(char *)"freya", (char *)"lsp", NULL};
        snprintf(input, sizeof input,
                 "Content-Length: %zu\r\n\r\n%s"
                 "Content-Length: %zu\r\n\r\n%s",
                 strlen(init), init, strlen(shutdown),
                 shutdown);
        result = run_cli(argv, input);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.out, "freya-lsp"));
        TEST_ASSERT_NOT_NULL(strstr(result.out, "\"id\":2"));
    }
}

#if defined(_WIN32)
static void remove_tree(const char *path) {
    char pattern[1024];
    WIN32_FIND_DATAA found;
    HANDLE handle;
    snprintf(pattern, sizeof pattern, "%s\\*", path);
    handle = FindFirstFileA(pattern, &found);
    if (handle != INVALID_HANDLE_VALUE) {
        do {
            char child[1024];
            if (strcmp(found.cFileName, ".") == 0 ||
                strcmp(found.cFileName, "..") == 0) {
                continue;
            }
            snprintf(child, sizeof child, "%s/%s", path,
                     found.cFileName);
            if (found.dwFileAttributes &
                FILE_ATTRIBUTE_DIRECTORY) {
                remove_tree(child);
            } else {
                remove(child);
            }
        } while (FindNextFileA(handle, &found));
        FindClose(handle);
    }
    cli_rmdir(path);
    remove(path);
}
#else
#include <dirent.h>
static void remove_tree(const char *path) {
    DIR *dir = opendir(path);
    if (dir != NULL) {
        struct dirent *entry;
        while ((entry = readdir(dir)) != NULL) {
            char child[1024];
            struct stat info;
            if (strcmp(entry->d_name, ".") == 0 ||
                strcmp(entry->d_name, "..") == 0) {
                continue;
            }
            snprintf(child, sizeof child, "%s/%s", path,
                     entry->d_name);
            if (lstat(child, &info) == 0 &&
                S_ISDIR(info.st_mode)) {
                remove_tree(child);
            } else {
                remove(child);
            }
        }
        closedir(dir);
    }
    cli_rmdir(path);
    remove(path);
}
#endif

/* Every refused build option combination, with its exact
   diagnostic. These are the explicitness contract: an
   option that does not apply is an error, never silently
   ignored. */
static void test_build_option_matrix(void) {
    static const struct {
        char *argv[8];
        const char *needle;
    } cases[] = {
        {{"freya", "build", "--target", "cpp", "x.frey", NULL},
         "unknown target 'cpp'"},
        {{"freya", "build", "--target=cpp", "x.frey", NULL},
         "unknown target 'cpp'"},
        {{"freya", "build", "--target", "rust", NULL},
         "unknown target 'rust'"},
        {{"freya", "build", "--target", NULL},
         "--target expects a value"},
        {{"freya", "build", "--target-triple",
          "x86_64-unknown-linux-gnu", NULL},
         "unknown option '--target-triple'"},
        {{"freya", "build", "--kind", "library", NULL},
         "unknown option '--kind'"},
        {{"freya", "build", "--backend", "cmake", NULL},
         "unknown option '--backend'"},
        {{"freya", "build", "--profile", "release", NULL},
         "unknown option '--profile'"},
        {{"freya", "build", "--toolchain", "clang", NULL},
         "unknown option '--toolchain'"},
        {{"freya", "build", "--cxx", "c++", NULL},
         "unknown option '--cxx'"},
        {{"freya", "build", "--sysroot", "/opt", NULL},
         "unknown option '--sysroot'"},
        {{"freya", "build", "--jobs", "2", NULL},
         "unknown option '--jobs'"},
        {{"freya", "build", "-j2", NULL},
         "unknown option '-j2'"},
        {{"freya", "build", "--daemon", NULL},
         "unknown option '--daemon'"},
        {{"freya", "build", "--hermetic", NULL},
         "unknown option '--hermetic'"},
        {{"freya", "build", "--remote-worker",
          "127.0.0.1:4711", NULL},
         "unknown option '--remote-worker'"},
        {{"freya", "build", "--single-file", NULL},
         "unknown option '--single-file'"},
        {{"freya", "build", "-o", "x.out", NULL},
         "unknown option '-o'"},
        {{"freya", "build", "--bogus", NULL},
         "unknown option '--bogus'"},
        {{"freya", "build", "one", "two", NULL},
         "unexpected argument 'two'"},
        {{"freya", "build", "--file", NULL},
         "--file expects a value"},
        {{"freya", "build", "--file", "a.frey", "--file",
          "b.frey", NULL},
         "--file is given more than once"},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        CliResult result = run_cli(cases[i].argv, NULL);
        TEST_ASSERT_EQUAL_INT_MESSAGE(2, result.status,
                                      result.err);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.err, cases[i].needle), result.err);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.err, "error[E1902]"), result.err);
        TEST_ASSERT_EQUAL_STRING("", result.out);
    }
}

static void test_declared_project_and_pkg(void) {
    const char *dir = "test_cli_proj_tmp";
    char cwd[4096];
    char buffer[65536];
    CliResult result;
    remove_tree(dir);
    remove_tree("test_cli_greeter_tmp");
    TEST_ASSERT_EQUAL_INT(0, cli_mkdir(dir));
    TEST_ASSERT_NOT_NULL(cli_getcwd(cwd, sizeof cwd));
    TEST_ASSERT_EQUAL_INT(0, cli_chdir(dir));
    {
        char *argv[] = {(char *)"freya", (char *)"pkg",
                        (char *)"init", NULL};
        expect_cli(argv, 2, NULL, "'init' is removed");
    }
    TEST_ASSERT_FALSE(file_exists("deps.frey"));
    {
        char *argv[] = {(char *)"freya", (char *)"pkg", NULL};
        expect_cli(argv, 2, NULL,
                   "usage: freya pkg <add|install>");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"pkg",
                        (char *)"bogus", NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1902]: unknown subcommand 'bogus'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"pkg",
                        (char *)"add", NULL};
        expect_cli(argv, 2, NULL, "usage: freya pkg add");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"build", NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1102]: build.frey is required");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"pkg",
                        (char *)"install", NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(2, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.err, "deps.frey"));
    }
    /* Scaffold: the standard shape, then refuse a second
       scaffold over it. */
    {
        char *argv[] = {(char *)"freya", (char *)"new", NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.out, "created"));
    }
    TEST_ASSERT_TRUE(file_exists("deps.frey"));
    TEST_ASSERT_TRUE(file_exists("build.frey"));
    TEST_ASSERT_TRUE(file_exists("src/main.frey"));
    TEST_ASSERT_FALSE(file_exists("freya.toml"));
    read_fixture("deps.frey", buffer, sizeof buffer);
    TEST_ASSERT_NOT_NULL(strstr(buffer, "d.package(\"app\""));
    {
        char *argv[] = {(char *)"freya", (char *)"new", NULL};
        expect_cli(argv, 1, NULL, "already exists");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"new",
                        (char *)"src", NULL};
        expect_cli(argv, 1, NULL, "'src' already exists");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"new",
                        (char *)"--bogus", NULL};
        expect_cli(argv, 2, NULL, "usage: freya new [name]");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"run",
                        (char *)"src/main.frey", NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_EQUAL_STRING("hello, freya\n", result.out);
    }
    /* Build checks the declared graph and writes
       nothing: no build directory, no artifact. */
    {
        char *argv[] = {(char *)"freya", (char *)"build", NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.err);
        TEST_ASSERT_NOT_NULL(
            strstr(result.out, "checked app-tests"));
    }
    TEST_ASSERT_FALSE(file_exists("build"));
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"app-tests", NULL};
        expect_cli(argv, 0, "checked app-tests", NULL);
    }
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"nosuch", NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(1, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.err, "nosuch"));
        TEST_ASSERT_NOT_NULL(
            strstr(result.err, "not declared"));
    }
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--file", (char *)"build.frey",
                        NULL};
        expect_cli(argv, 0, "checked app-tests", NULL);
    }
    /* pkg add a path dependency: recorded in deps.frey,
       locked in place with no vendor copy; adding it again
       is refused; hostile names and sources are refused. */
    TEST_ASSERT_EQUAL_INT(0, cli_chdir(".."));
    TEST_ASSERT_EQUAL_INT(0, cli_mkdir("test_cli_greeter_tmp"));
    write_fixture("test_cli_greeter_tmp/deps.frey",
                  "FROM std IMPORT deps\n"
                  "\n"
                  "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
                  "\td.package(\"greeter\", version: \"0.2.0\")\n"
                  "\tRETURN d.manifest(ARRAY END)\n"
                  "END FUNCTION manifest\n");
    write_fixture("test_cli_greeter_tmp/mod.frey",
                  "EXPORT FUNCTION greet() RETURNS IMMUTABLE VALUE string:\n"
                  "\tRETURN \"hi\"\n"
                  "END FUNCTION greet\n");
    TEST_ASSERT_EQUAL_INT(0, cli_chdir(dir));
#if defined(_WIN32)
    _putenv_s("FREYA_PACKAGES", "../test_cli_store_tmp");
#else
    setenv("FREYA_PACKAGES", "../test_cli_store_tmp", 1);
#endif
    {
        char *argv[] = {(char *)"freya", (char *)"pkg",
                        (char *)"add", (char *)"greeter",
                        (char *)"--path",
                        (char *)"../test_cli_greeter_tmp", NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.err);
        TEST_ASSERT_NOT_NULL(strstr(result.out, "added greeter"));
    }
    read_fixture("deps.frey", buffer, sizeof buffer);
    TEST_ASSERT_NOT_NULL(strstr(
        buffer, "d.path(\"greeter\", "
                "\"../test_cli_greeter_tmp\")"));
    TEST_ASSERT_FALSE(file_exists("vendor/greeter/mod.frey"));
    read_fixture("freya.lock", buffer, sizeof buffer);
    TEST_ASSERT_NOT_NULL(strstr(
        buffer, "greeter\t0.2.0\tpath:../test_cli_greeter_tmp\t-"));
    {
        char *argv[] = {(char *)"freya", (char *)"pkg",
                        (char *)"add", (char *)"greeter",
                        (char *)"--path",
                        (char *)"../test_cli_greeter_tmp", NULL};
        expect_cli(argv, 1, NULL, "is already declared");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"pkg",
                        (char *)"add", (char *)"9bad",
                        (char *)"--path", (char *)"../x", NULL};
        expect_cli(argv, 2, NULL,
                   "cannot be recorded as a deps.frey binding");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"pkg",
                        (char *)"add", (char *)"other",
                        (char *)"--path", (char *)"../x\"y",
                        NULL};
        expect_cli(argv, 2, NULL, "contain no quotes");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"pkg",
                        (char *)"add", (char *)"other",
                        (char *)"--git", (char *)"https://x",
                        (char *)"--tag", NULL};
        expect_cli(argv, 2, NULL, "declares no value");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"pkg",
                        (char *)"add", (char *)"other",
                        (char *)"--git", (char *)"https://x",
                        (char *)"--tag", (char *)"v1",
                        (char *)"--rev", (char *)"abc", NULL};
        expect_cli(argv, 2, NULL,
                   "unknown or repeated git option '--rev'");
    }
    /* The path package imports and runs by crate name:
       deps.frey plus freya.lock declare it, build.frey
       declares no crate over it. */
    write_fixture("build.frey",
                  "FROM std IMPORT build\n"
                  "\n"
                  "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
                  "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"src/main.frey\")\n"
                  "\tRETURN b.graph(ARRAY app END)\n"
                  "END FUNCTION targets\n");
    write_fixture("src/main.frey",
                  "FROM greeter IMPORT greeter AS g\n"
                  "\n"
                  "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                  "\tprint(g::greet())\n"
                  "END FUNCTION main\n");
    {
        char *argv[] = {(char *)"freya", (char *)"run",
                        (char *)"src/main.frey", NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_EQUAL_STRING("hi\n", result.out);
    }
    /* pkg install relocks; the removed vendor and update
       spellings are unknown subcommands. */
    {
        char *argv[] = {(char *)"freya", (char *)"pkg",
                        (char *)"install", NULL};
        expect_cli(argv, 0, NULL, NULL);
    }
    {
        char *argv[] = {(char *)"freya", (char *)"pkg",
                        (char *)"vendor", NULL};
        expect_cli(argv, 2, NULL,
                   "unknown subcommand 'vendor'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"pkg",
                        (char *)"update", NULL};
        expect_cli(argv, 2, NULL,
                   "unknown subcommand 'update'");
    }
    TEST_ASSERT_EQUAL_INT(0, cli_chdir(cwd));
    remove_tree(dir);
    remove_tree("test_cli_greeter_tmp");
    remove_tree("test_cli_store_tmp");
#if defined(_WIN32)
    _putenv_s("FREYA_PACKAGES", "");
#else
    unsetenv("FREYA_PACKAGES");
#endif
}

static void test_cli_dispatch_errors(void) {
    CliResult result;
    {
        char *argv[] = {(char *)"freya", (char *)"chek",
                        (char *)"x.frey", NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1902]: unknown command 'chek'; "
                   "did you mean 'check'?");
    }
    {
        char *argv[] = {(char *)"freya",
                        (char *)"nosuchcmd", NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1902]: unknown command "
                   "'nosuchcmd'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"lsp",
                        (char *)"extra", NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(2, result.status);
        TEST_ASSERT_NOT_NULL(strstr(
            result.err,
            "freya lsp: error[E1902]: unexpected argument "
            "'extra'; 'lsp' takes no arguments"));
        TEST_ASSERT_NULL(
            strstr(result.err, "unknown command 'lsp'"));
    }
    {
        char *argv[] = {(char *)"freya", (char *)"repl",
                        (char *)"extra", NULL};
        expect_cli(argv, 2, NULL,
                   "freya repl: error[E1902]: unexpected "
                   "argument 'extra'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"debug",
                        (char *)"a.frey", (char *)"b.frey",
                        NULL};
        expect_cli(argv, 2, NULL,
                   "freya debug: error[E1902]: unexpected "
                   "argument 'b.frey'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"pkg",
                        (char *)"install", (char *)"extra",
                        NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1902]: unexpected argument "
                   "'extra'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"doc",
                        (char *)"a.frey", (char *)"b.frey",
                        NULL};
        expect_cli(argv, 2, NULL,
                   "freya doc: error[E1902]: unexpected "
                   "argument 'b.frey'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"--help",
                        (char *)"extra", NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1902]: '--help' takes no "
                   "arguments");
    }
    {
        char *argv[] = {(char *)"freya",
                        (char *)"--version",
                        (char *)"extra", NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1902]: '--version' takes no "
                   "arguments");
    }
}

static void test_cli_per_command_help(void) {
    CliResult result;
    static const char *const commands[] = {
        "run", "check", "disasm", "build", "test", "fmt",
        "repl", "debug", "new", "doctor", "pkg", "lsp",
        "lint", "doc",
        "bench",
    };
    size_t i;
    /* Per-command help for every command: stdout, status
       0, empty stderr, and the command's own usage. */
    for (i = 0; i < sizeof commands / sizeof commands[0];
         i++) {
        char needle[64];
        char *argv[] = {(char *)"freya",
                        (char *)commands[i],
                        (char *)"--help", NULL};
        snprintf(needle, sizeof needle, "usage: freya %s",
                 commands[i]);
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      commands[i]);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.out, needle), result.out);
        TEST_ASSERT_EQUAL_STRING("", result.err);
    }
    {
        char *argv[] = {(char *)"freya", (char *)"run",
                        (char *)"--no-jit",
                        (char *)"--help", NULL};
        expect_cli(argv, 0, "usage: freya run", NULL);
    }
    {
        char *argv[] = {(char *)"freya", (char *)"pkg",
                        (char *)"add", (char *)"--help",
                        NULL};
        expect_cli(argv, 0, "usage: freya pkg", NULL);
    }
    {
        char *argv[] = {(char *)"freya", (char *)"fmt",
                        (char *)"--check",
                        (char *)"--help", NULL};
        expect_cli(argv, 0, "usage: freya fmt", NULL);
    }
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--help", NULL};
        expect_cli(argv, 0, "usage: freya build", NULL);
    }
}

static void test_cli_usage_codes_and_cannot_read(void) {
    CliResult result;
    const char *path = "test_cli_dispatch.frey";
    /* Help after the entry file belongs to the program. */
    write_fixture(path,
                  "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                  "\tprint(len(args()))\n"
                  "\tprint(args() AT 0)\n"
                  "END FUNCTION main\n");
    {
        char *argv[] = {(char *)"freya", (char *)"run",
                        (char *)path, (char *)"--help",
                        NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_EQUAL_STRING("1\n--help\n", result.out);
    }
    {
        char *argv[] = {(char *)"freya", (char *)"bench",
                        (char *)path, (char *)"extra",
                        NULL};
        expect_cli(argv, 2, NULL,
                   "freya bench: error[E1902]: unexpected "
                   "argument 'extra'");
    }
    remove(path);
    {
        char *argv[] = {(char *)"freya", (char *)"run",
                        NULL};
        expect_cli(argv, 2, NULL,
                   "freya run: error[E1902]: expected a "
                   "file");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"run",
                        (char *)"--bogus", NULL};
        expect_cli(argv, 2, NULL,
                   "freya run: error[E1902]: unknown "
                   "option '--bogus'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"check",
                        (char *)"--no-jit", NULL};
        expect_cli(argv, 2, NULL,
                   "freya check: error[E1902]: unknown "
                   "option '--no-jit'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"disasm",
                        (char *)"a.frey", (char *)"b.frey",
                        NULL};
        expect_cli(argv, 2, NULL,
                   "freya disasm: error[E1902]: unexpected "
                   "argument 'b.frey'");
    }
    /* Cannot-read distinguishes missing from directory
       by the operating-system reason. */
    remove("test_cli_absent.frey");
    {
        char *argv[] = {(char *)"freya", (char *)"check",
                        (char *)"test_cli_absent.frey",
                        NULL};
        expect_cli(argv, 2, NULL,
                   "cannot read 'test_cli_absent.frey': "
                   "No such file");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"check",
                        (char *)".", NULL};
        expect_cli(argv, 2, NULL,
                   "cannot read '.': Is a directory");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"fmt",
                        (char *)".", NULL};
        expect_cli(argv, 2, NULL,
                   "freya fmt: error[E1102]: cannot read "
                   "'.': Is a directory");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--bogus", NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1902]: unknown option "
                   "'--bogus'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"a.frey", (char *)"b.frey",
                        NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1902]: unexpected argument "
                   "'b.frey'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"bench",
                        (char *)"--runs", (char *)"abc",
                        (char *)"x.frey", NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1902]: --runs expects an "
                   "integer in 1..100000, found 'abc'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"daemon",
                        NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1902]: unknown command 'daemon'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"pkg",
                        (char *)"bogus", NULL};
        expect_cli(argv, 2, NULL,
                   "unknown subcommand 'bogus'; supported "
                   "subcommands are 'add' and 'install'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"lint",
                        (char *)"--bogus", NULL};
        expect_cli(argv, 2, NULL,
                   "freya lint: error[E1902]: unknown "
                   "option '--bogus'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"doc",
                        (char *)"--bogus", NULL};
        expect_cli(argv, 2, NULL,
                   "freya doc: error[E1902]: unknown "
                   "option '--bogus'");
    }
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_help_version_and_usage_errors);
    RUN_TEST(test_run_check_disasm_bench);
    RUN_TEST(test_run_program_args_and_errors);
    RUN_TEST(test_fmt_command);
    RUN_TEST(test_lint_and_doc_commands);
    RUN_TEST(test_doctor_command);
    RUN_TEST(test_test_command);
    RUN_TEST(test_repl_debug_lsp_dispatch);
    RUN_TEST(test_build_option_matrix);
    RUN_TEST(test_declared_project_and_pkg);
    RUN_TEST(test_cli_dispatch_errors);
    RUN_TEST(test_cli_per_command_help);
    RUN_TEST(test_cli_usage_codes_and_cannot_read);
    return UNITY_END();
}
