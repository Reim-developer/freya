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
    "private function main() -> void:\n"
    "\tprint(\"hello, cli\")\n"
    "end\n";

static void test_help_version_and_usage_errors(void) {
    CliResult result;
    {
        char *argv[] = {(char *)"freya", (char *)"--help", NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.out, "usage: freya run"));
        TEST_ASSERT_NOT_NULL(strstr(result.out, "freya daemon"));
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
                      "import std::fs from std as fs\n"
                      "private function main() -> void:\n"
                      "\tvar written: Result<int, string> = "
                      "fs::write(\"test_cli_bench_once.frey\", "
                      "\"not freya at all\")\n"
                      "\tprint(written.unwrap_or(-1) > 0)\n"
                      "\tprint(\"bench-once\")\n"
                      "end\n");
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
                  "private function main() -> void:\n"
                  "\tprint(len(args()))\n"
                  "\tprint(args()[0])\n"
                  "\tprint(args()[1])\n"
                  "end\n");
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
                  "private function main() -> void:\n"
                  "\tvar x: int = \"nope\"\n"
                  "\tprint(x)\n"
                  "end\n");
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
                  "private function main() -> void:\n"
                  "\tprint(1 / 0)\n"
                  "end\n");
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
                  "public function f() -> int:\n"
                  "\treturn 1\n"
                  "end\n");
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
                  "private function main( )->void:\n"
                  "print( 1 )\n"
                  "end\n");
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
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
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
    write_fixture(path, "private function main() -> void:\n"
                        "\tprint(\"unterminated)\nend\n");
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
                 "private function main() -> void:   \n"
                 "\t// %s\n"
                 "\tprint(1)\n"
                 "end\n",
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
                  "private function main() -> void:\n"
                  "\tvar x: int = \"nope\"\n"
                  "\tprint(x)\n"
                  "end\n");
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
       comments and drops private ones. */
    write_fixture(path,
                  "// Adds two numbers.\n"
                  "// Exactly.\n"
                  "public function add(left: int, "
                  "right: int) -> int:\n"
                  "\treturn left + right\n"
                  "end\n"
                  "\n"
                  "private function helper() -> int:\n"
                  "\treturn 0\n"
                  "end\n"
                  "\n"
                  "// A point.\n"
                  "public struct Point:\n"
                  "\tpublic x: int\n"
                  "end\n");
    {
        char *argv[] = {(char *)"freya", (char *)"doc",
                        (char *)path, NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.out, "# test_cli_"));
        TEST_ASSERT_NOT_NULL(strstr(
            result.out,
            "## `public function add(left: int, "
            "right: int) -> int:`"));
        TEST_ASSERT_NOT_NULL(
            strstr(result.out, "Adds two numbers."));
        TEST_ASSERT_NOT_NULL(strstr(result.out, "Exactly."));
        TEST_ASSERT_NOT_NULL(
            strstr(result.out, "## `public struct Point:`"));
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
    /* The verdict depends on the machine, the report shape
       does not: every probed role is named and the final
       line agrees with the exit status. */
    {
        char *argv[] = {(char *)"freya", (char *)"doctor",
                        NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_TRUE(result.status == 0 ||
                         result.status == 1);
        TEST_ASSERT_NOT_NULL(
            strstr(result.out, "standard library:"));
        TEST_ASSERT_NOT_NULL(strstr(result.out, "C++ compiler"));
        TEST_ASSERT_NOT_NULL(strstr(result.out, "archiver"));
        TEST_ASSERT_NOT_NULL(strstr(result.out, "CMake"));
        TEST_ASSERT_NOT_NULL(strstr(result.out, "Bazel"));
        if (result.status == 0) {
            TEST_ASSERT_NOT_NULL(
                strstr(result.out, "doctor: toolchains ready"));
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
                  "private function double(n: int) -> int:\n"
                  "\treturn n * 2\n"
                  "end\n"
                  "test \"doubles\":\n"
                  "\tassert_eq(double(21), 42)\n"
                  "end\n"
                  "test \"later\" skip:\n"
                  "\tassert_eq(1, 2)\n"
                  "end\n");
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
                  "test \"fails\":\n"
                  "\tassert_eq(2 + 2, 5, \"math\")\n"
                  "end\n");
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
        result = run_cli(argv, "var x: int = 40\nx + 2\n");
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
        char *argv[10];
        const char *needle;
    } cases[] = {
        {{"freya", "build", "--backend", "make", NULL},
         "unsupported backend 'make'"},
        {{"freya", "build", "--profile", "fast", NULL},
         "unsupported profile 'fast'"},
        {{"freya", "build", "--kind", "shared", NULL},
         "unsupported kind 'shared'"},
        {{"freya", "build", "--toolchain", "clang", NULL},
         "unsupported toolchain 'clang'"},
        {{"freya", "build", "--jobs", "0", NULL},
         "--jobs expects a positive integer, found '0'"},
        {{"freya", "build", "--jobs=1025", NULL},
         "--jobs expects a positive integer, found '1025'"},
        {{"freya", "build", "--jobs", "many", NULL},
         "--jobs expects a positive integer, found 'many'"},
        {{"freya", "build", "-j", NULL},
         "-j expects a value"},
        {{"freya", "build", "-j0", NULL},
         "-j expects a positive integer, found '0'"},
        {{"freya", "build", "--daemon-idle-seconds", "0", NULL},
         "--daemon-idle-seconds expects an integer in "
         "1..86400, found '0'"},
        {{"freya", "build", "--daemon", "--no-daemon", NULL},
         "--daemon and --no-daemon conflict"},
        {{"freya", "build", "--bogus", NULL},
         "unknown option '--bogus'"},
        {{"freya", "build", "one", "two", NULL},
         "exactly one input file or target is expected"},
        {{"freya", "build", "--backend", NULL},
         "--backend expects a value"},
        {{"freya", "build", "-o", NULL},
         "-o expects a value"},
        {{"freya", "build", "--single-file", NULL},
         "belong to the --target cpp form"},
        {{"freya", "build", "hello.frey", NULL},
         "is a Freya module; build it with --target cpp"},
        {{"freya", "build", "--generator", "Ninja", NULL},
         "--generator only applies with --configure or "
         "--build"},
        {{"freya", "build", "--target", "rust", "x.frey", NULL},
         "unsupported target 'rust'"},
        {{"freya", "build", "--target", "cpp", NULL},
         "--target cpp expects an input file"},
        {{"freya", "build", "--target", "cpp", "x.frey",
          "--file", "build.frey", NULL},
         "--file names a build.frey graph and does not "
         "combine with --target cpp"},
        {{"freya", "build", "--target", "cpp", "x.frey",
          "--daemon", NULL},
         "belong to the build.frey form"},
        {{"freya", "build", "--target", "cpp", "x.frey",
          "--single-file", "--out-dir", "proj", NULL},
         "--single-file takes only -o"},
        {{"freya", "build", "--target", "cpp", "x.frey",
          "-o", "x.cpp", NULL},
         "-o names the single-file output and needs "
         "--single-file"},
        {{"freya", "build", "--target", "cpp", "x.frey",
          "--generate-only", NULL},
         "--generate-only writes the native backend's"},
        {{"freya", "build", "--target", "cpp", "x.frey",
          "--backend", "native", "--generate-only",
          "--hermetic", NULL},
         "--generate-only executes no actions"},
        {{"freya", "build", "--target", "cpp", "x.frey",
          "--backend", "native", "--configure", NULL},
         "the native backend builds directly"},
        {{"freya", "build", "--target", "cpp", "x.frey",
          "--explain", NULL},
         "--explain, --cache-dir, and toolchain options "
         "need the native backend"},
        {{"freya", "build", "--target", "cpp", "x.frey",
          "--generator", "Ninja", NULL},
         "--generator only applies with --configure or "
         "--build"},
        {{"freya", "build", "--target", "cpp", "x.frey",
          "--backend", "bazel", "--configure", NULL},
         "--configure runs the CMake configure step"},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        CliResult result = run_cli(cases[i].argv, NULL);
        TEST_ASSERT_EQUAL_INT_MESSAGE(2, result.status,
                                      result.err);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.err, cases[i].needle), result.err);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.err, "error[E"), result.err);
    }
}

static void test_build_cpp_forms(void) {
    const char *dir = "test_cli_build_tmp";
    char buffer[65536];
    CliResult result;
    remove_tree(dir);
    TEST_ASSERT_EQUAL_INT(0, cli_mkdir(dir));
    write_fixture("test_cli_build_tmp/hello.frey", HELLO);
    /* Single file, explicit -o: one translation unit with
       a main, and no project directory beside it. */
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--target", (char *)"cpp",
                        (char *)"test_cli_build_tmp/hello.frey",
                        (char *)"--single-file", (char *)"-o",
                        (char *)"test_cli_build_tmp/hello.cpp",
                        NULL};
        expect_cli(argv, 0, NULL, NULL);
    }
    read_fixture("test_cli_build_tmp/hello.cpp", buffer,
                 sizeof buffer);
    /* The embedded runtime puts the program body far into
       the file; the header names the generator and the
       runtime template it embedded. */
    TEST_ASSERT_NOT_NULL(strstr(
        buffer, "Generated by freya build --target cpp"));
    TEST_ASSERT_NOT_NULL(
        strstr(buffer, "freya_cpp_core.hpp"));
    /* Single file, default output name beside the entry. */
    remove("test_cli_build_tmp/hello.cpp");
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--target=cpp",
                        (char *)"test_cli_build_tmp/hello.frey",
                        (char *)"--single-file", NULL};
        expect_cli(argv, 0, NULL, NULL);
    }
    TEST_ASSERT_TRUE(file_exists("test_cli_build_tmp/hello.cpp"));
    /* A program reaching the support primitives gets the
       archive beside the generated file; naming the
       archive itself as -o is refused. */
    write_fixture("test_cli_build_tmp/hash.frey",
                  "import std::crypto from std as crypto\n"
                  "private function main() -> void:\n"
                  "\tprint(crypto::sha256(\"freya\"))\n"
                  "end\n");
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--target", (char *)"cpp",
                        (char *)"test_cli_build_tmp/hash.frey",
                        (char *)"--single-file", (char *)"-o",
                        (char *)"test_cli_build_tmp/hash.cpp",
                        NULL};
        expect_cli(argv, 0, NULL, NULL);
    }
    TEST_ASSERT_TRUE(
        file_exists("test_cli_build_tmp/hash.cpp"));
    TEST_ASSERT_TRUE(file_exists(
        "test_cli_build_tmp/libfreya_cpp_support_bundle.a") ||
        file_exists(
            "test_cli_build_tmp/freya_cpp_support_bundle.lib"));
    {
        char *argv[] = {
            (char *)"freya", (char *)"build",
            (char *)"--target", (char *)"cpp",
            (char *)"test_cli_build_tmp/hash.frey",
            (char *)"--single-file", (char *)"-o",
            (char *)"test_cli_build_tmp/"
                    "libfreya_cpp_support_bundle.a",
            NULL};
        result = run_cli(argv, NULL);
#if defined(_WIN32)
        /* The archive name differs; the write itself is
           the contract there. */
        TEST_ASSERT_EQUAL_INT(0, result.status);
#else
        TEST_ASSERT_EQUAL_INT(2, result.status);
        TEST_ASSERT_NOT_NULL(strstr(
            result.err, "is the support archive path"));
#endif
    }
    /* CMake project form: renders, reports, and the
       generated project names the target. */
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--target", (char *)"cpp",
                        (char *)"test_cli_build_tmp/hello.frey",
                        (char *)"--out-dir",
                        (char *)"test_cli_build_tmp/proj",
                        (char *)"--profile", (char *)"debug",
                        NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_NOT_NULL(strstr(
            result.out,
            "wrote test_cli_build_tmp/proj (cmake backend, "
            "debug profile)"));
    }
    TEST_ASSERT_TRUE(file_exists(
        "test_cli_build_tmp/proj/CMakeLists.txt"));
    read_fixture("test_cli_build_tmp/proj/CMakeLists.txt",
                 buffer, sizeof buffer);
    TEST_ASSERT_NOT_NULL(strstr(buffer, "hello"));
    /* Bazel project form renders a workspace instead. */
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--target", (char *)"cpp",
                        (char *)"test_cli_build_tmp/hello.frey",
                        (char *)"--backend", (char *)"bazel",
                        (char *)"--out-dir",
                        (char *)"test_cli_build_tmp/proj-bazel",
                        (char *)"--name", (char *)"greeting",
                        NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_NOT_NULL(
            strstr(result.out, "(bazel backend,"));
    }
    TEST_ASSERT_TRUE(file_exists(
        "test_cli_build_tmp/proj-bazel/BUILD.bazel") ||
        file_exists("test_cli_build_tmp/proj-bazel/BUILD"));
    /* Native generate-only writes sources, no CMake. */
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--target", (char *)"cpp",
                        (char *)"test_cli_build_tmp/hello.frey",
                        (char *)"--backend", (char *)"native",
                        (char *)"--generate-only",
                        (char *)"--out-dir",
                        (char *)"test_cli_build_tmp/native-gen",
                        NULL};
        expect_cli(argv, 0, NULL, NULL);
    }
    TEST_ASSERT_TRUE(file_exists(
        "test_cli_build_tmp/native-gen/src/main.cpp"));
    TEST_ASSERT_FALSE(file_exists(
        "test_cli_build_tmp/native-gen/CMakeLists.txt"));
    /* Library kind needs no main; binary kind does. */
    write_fixture("test_cli_build_tmp/lib.frey",
                  "public function answer() -> int:\n"
                  "\treturn 42\n"
                  "end\n");
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--target", (char *)"cpp",
                        (char *)"test_cli_build_tmp/lib.frey",
                        (char *)"--kind", (char *)"library",
                        (char *)"--out-dir",
                        (char *)"test_cli_build_tmp/lib-proj",
                        NULL};
        expect_cli(argv, 0, "wrote", NULL);
    }
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--target", (char *)"cpp",
                        (char *)"test_cli_build_tmp/lib.frey",
                        (char *)"--out-dir",
                        (char *)"test_cli_build_tmp/bin-proj",
                        NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(1, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.err, "main"));
    }
    /* Missing entry is the file error, status 2. */
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--target", (char *)"cpp",
                        (char *)"test_cli_build_tmp/absent.frey",
                        (char *)"--single-file", NULL};
        expect_cli(argv, 2, NULL, "error[E1102]: cannot read");
    }
    remove_tree(dir);
}

/* The declared project flow end to end in a scratch
   directory: scaffold, explain, render both project
   backends, refuse the combinations that do not apply,
   add a path dependency, and run the scaffolded entry.
   The working directory is restored whatever happens. */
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
    /* Explain renders nothing and names the plan. */
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--explain", NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.out, "backend cmake"));
        TEST_ASSERT_NOT_NULL(strstr(result.out, "app"));
        TEST_ASSERT_NOT_NULL(strstr(result.out, "would write"));
    }
    TEST_ASSERT_FALSE(file_exists("build/CMakeLists.txt"));
    /* CMake render, then Bazel render, then the selected
       target form and an unknown selected target. */
    {
        char *argv[] = {(char *)"freya", (char *)"build", NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.out, "wrote"));
        TEST_ASSERT_NOT_NULL(
            strstr(result.out, "(cmake backend,"));
    }
    TEST_ASSERT_TRUE(file_exists("build/CMakeLists.txt"));
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--backend", (char *)"bazel",
                        (char *)"--out-dir",
                        (char *)"build-bazel", NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_NOT_NULL(
            strstr(result.out, "(bazel backend,"));
    }
    TEST_ASSERT_TRUE(file_exists("build-bazel/BUILD.bazel") ||
                     file_exists("build-bazel/BUILD"));
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"app", (char *)"--out-dir",
                        (char *)"build-app", NULL};
        expect_cli(argv, 0, "wrote", NULL);
    }
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"nosuch", NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(1, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.err, "nosuch"));
    }
    /* Combinations the declared form refuses after
       analysis: toolchain and cache options on the cmake
       backend, configure on bazel, generator off cmake. */
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--cxx", (char *)"c++", NULL};
        expect_cli(argv, 2, NULL,
                   "toolchain options need the native backend");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--cache-dir", (char *)"cache",
                        NULL};
        expect_cli(argv, 2, NULL,
                   "--cache-dir needs the native backend");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--hermetic", NULL};
        expect_cli(argv, 2, NULL,
                   "hermetic execution, the remote cache, "
                   "and the remote worker belong to the "
                   "native backend");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--remote-worker",
                        (char *)"127.0.0.1:4711", NULL};
        expect_cli(argv, 2, NULL,
                   "hermetic execution, the remote cache, "
                   "and the remote worker belong to the "
                   "native backend");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--backend", (char *)"bazel",
                        (char *)"--configure", NULL};
        expect_cli(argv, 2, NULL,
                   "bazel has no configure step");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--backend", (char *)"native",
                        (char *)"--configure", NULL};
        expect_cli(argv, 2, NULL,
                   "the native backend builds directly");
    }
    /* pkg add a path dependency: recorded in deps.frey,
       locked in place with no vendor copy; adding it again
       is refused; hostile names and sources are refused. */
    TEST_ASSERT_EQUAL_INT(0, cli_chdir(".."));
    TEST_ASSERT_EQUAL_INT(0, cli_mkdir("test_cli_greeter_tmp"));
    write_fixture("test_cli_greeter_tmp/deps.frey",
                  "import std::deps from std as deps\n\n"
                  "public function manifest(d: deps::Deps) "
                  "-> deps::Manifest:\n"
                  "\td.package(\"greeter\", version: "
                  "\"0.2.0\")\n"
                  "\treturn d.manifest([])\n"
                  "end\n");
    write_fixture("test_cli_greeter_tmp/mod.frey",
                  "public function greet() -> string:\n"
                  "\treturn \"hi\"\n"
                  "end\n");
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
                  "import std::build from std as build\n\n"
                  "public function targets(b: build::Builder) "
                  "-> build::Graph:\n"
                  "\tvar app: build::Target = "
                  "b.freya_binary(\"app\", "
                  "entry: \"src/main.frey\")\n"
                  "\treturn b.graph([app])\nend\n");
    write_fixture("src/main.frey",
                  "import greeter from greeter as g\n\n"
                  "private function main() -> void:\n"
                  "\tprint(g::greet())\n"
                  "end\n");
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

static void test_daemon_command(void) {
    const char *dir = "test_cli_daemon_tmp";
    CliResult result;
    remove_tree(dir);
    TEST_ASSERT_EQUAL_INT(0, cli_mkdir(dir));
    write_fixture("test_cli_daemon_tmp/build.frey",
                  "import std::build from std as build\n\n"
                  "public function targets(b: "
                  "build::Builder) -> build::Graph:\n"
                  "\tvar app: build::Target = "
                  "b.freya_binary(\"app\", entry: "
                  "\"main.frey\")\n"
                  "\treturn b.graph([app])\n"
                  "end\n");
    /* No daemon: status is 1, stop is 0, both say so. */
    {
        char *argv[] = {(char *)"freya", (char *)"daemon",
                        (char *)"status", (char *)"--file",
                        (char *)"test_cli_daemon_tmp/build.frey",
                        NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(1, result.status);
        TEST_ASSERT_NOT_NULL(
            strstr(result.out, "no build daemon running for "));
        TEST_ASSERT_NOT_NULL(strstr(result.out, dir));
    }
    {
        char *argv[] = {(char *)"freya", (char *)"daemon",
                        (char *)"stop",
                        (char *)"--file=test_cli_daemon_tmp/"
                        "build.frey",
                        NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_NOT_NULL(
            strstr(result.out, "no build daemon running"));
    }
    /* Stale state from a dead daemon is cleaned by the
       status check, not reported as running. */
    TEST_ASSERT_EQUAL_INT(
        0, cli_mkdir("test_cli_daemon_tmp/.freya-daemon"));
    write_fixture("test_cli_daemon_tmp/.freya-daemon/state",
                  "port=1\n"
                  "pid=999999\n"
                  "token=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
                  "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n"
                  "version=0.0.0\n"
                  "executable=/nonexistent/freya\n");
    {
        char *argv[] = {(char *)"freya", (char *)"daemon",
                        (char *)"status", (char *)"--file",
                        (char *)"test_cli_daemon_tmp/build.frey",
                        NULL};
        result = run_cli(argv, NULL);
        TEST_ASSERT_EQUAL_INT(1, result.status);
        TEST_ASSERT_NOT_NULL(
            strstr(result.out, "no build daemon running"));
    }
    TEST_ASSERT_FALSE(
        file_exists("test_cli_daemon_tmp/.freya-daemon/state"));
    /* Malformed state is likewise absent, not a crash. */
    write_fixture("test_cli_daemon_tmp/.freya-daemon/state",
                  "not a state file\n\x01\x02 garbage\n");
    {
        char *argv[] = {(char *)"freya", (char *)"daemon",
                        (char *)"stop", (char *)"--file",
                        (char *)"test_cli_daemon_tmp/build.frey",
                        NULL};
        expect_cli(argv, 0, "no build daemon running", NULL);
    }
    remove_tree(dir);
    {
        char *argv[] = {(char *)"freya", (char *)"daemon",
                        NULL};
        expect_cli(argv, 2, NULL, "usage: freya");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"daemon",
                        (char *)"bogus", NULL};
        expect_cli(argv, 2, NULL,
                   "unknown command 'bogus'; supported "
                   "commands are 'stop' and 'status'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"daemon",
                        (char *)"status", (char *)"--bogus",
                        NULL};
        expect_cli(argv, 2, NULL,
                   "freya daemon status: error[E1902]: "
                   "unknown option '--bogus'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"daemon",
                        (char *)"serve", NULL};
        expect_cli(argv, 2, NULL,
                   "--root <dir> and an idle timeout of "
                   "1..86400 seconds are expected");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"daemon",
                        (char *)"serve", (char *)"--root",
                        (char *)".", (char *)"--idle-seconds",
                        (char *)"0", NULL};
        expect_cli(argv, 2, NULL,
                   "--idle-seconds expects an integer in "
                   "1..86400, found '0'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"daemon",
                        (char *)"serve", (char *)"--bogus",
                        NULL};
        expect_cli(argv, 2, NULL,
                   "freya daemon serve: error[E1902]: "
                   "unknown option '--bogus'");
    }
}

/* Dispatch, help, and usage-code contract: every command
   is table-dispatched, an extra argument to a fixed-arity
   command names that command (never "unknown command"),
   --help works per command and in option positions
   without swallowing program arguments, the same mistake
   carries E1902 in every spelling, and cannot-read names
   the operating-system reason. */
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
        "repl", "debug", "new", "doctor", "daemon",
        "build-worker", "pkg", "lsp", "lint", "doc",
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
        char *argv[] = {(char *)"freya", (char *)"daemon",
                        (char *)"status",
                        (char *)"--help", NULL};
        expect_cli(argv, 0, "usage: freya daemon", NULL);
    }
    {
        char *argv[] = {(char *)"freya", (char *)"fmt",
                        (char *)"--check",
                        (char *)"--help", NULL};
        expect_cli(argv, 0, "usage: freya fmt", NULL);
    }
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--jobs", (char *)"2",
                        (char *)"--help", NULL};
        expect_cli(argv, 0, "usage: freya build", NULL);
    }
}

static void test_cli_usage_codes_and_cannot_read(void) {
    CliResult result;
    const char *path = "test_cli_dispatch.frey";
    /* Help after the entry file belongs to the program. */
    write_fixture(path,
                  "private function main() -> void:\n"
                  "\tprint(len(args()))\n"
                  "\tprint(args()[0])\n"
                  "end\n");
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
    /* --jobs and -j are the same mistake, same code; an
       unknown build option is never parsed as jobs. */
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"--jobs", (char *)"abc",
                        NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1902]: --jobs expects a "
                   "positive integer, found 'abc'");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"-j", (char *)"abc", NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1902]: -j expects a positive "
                   "integer, found 'abc'");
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
                        (char *)"--jobs", NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1902]: --jobs expects a value");
    }
    {
        char *argv[] = {(char *)"freya", (char *)"build",
                        (char *)"a.frey", (char *)"b.frey",
                        NULL};
        expect_cli(argv, 2, NULL,
                   "error[E1902]: exactly one input file "
                   "or target is expected");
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
                   "error[E1902]: expected 'stop' or "
                   "'status'");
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
    RUN_TEST(test_build_cpp_forms);
    RUN_TEST(test_declared_project_and_pkg);
    RUN_TEST(test_daemon_command);
    RUN_TEST(test_cli_dispatch_errors);
    RUN_TEST(test_cli_per_command_help);
    RUN_TEST(test_cli_usage_codes_and_cannot_read);
    return UNITY_END();
}
