#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../test_util.h"
#include "freya/tools.h"
#include "unity.h"

/* Regression: freya fmt validated lexing only and freya doc
   validated nothing, so both succeeded on syntactically
   invalid files. fmt --check was a false-green CI gate, fmt
   rewrote garbage in place ("garbage @@@" became
   "garbage @ @ @", exit 0), and doc emitted an empty page
   with exit 0. Both now parse the file first and refuse on
   a syntax error: diagnostics on stderr, nonzero status,
   the file byte-identical. Parsing is the whole gate, not
   checking: a file with a type error but valid syntax still
   formats, as with rustfmt, because the formatter is
   token-based and lint owns checker diagnostics. */

static const char *fixture_path = "regression120_fixture.frey";

static void write_fixture(const char *source) {
    FILE *file = fopen(fixture_path, "wb");
    TEST_ASSERT_NOT_NULL(file);
    fputs(source, file);
    fclose(file);
}

static void read_fixture(char *buffer, size_t capacity) {
    FILE *file = fopen(fixture_path, "rb");
    size_t got;
    TEST_ASSERT_NOT_NULL(file);
    got = fread(buffer, 1, capacity - 1, file);
    buffer[got] = '\0';
    fclose(file);
}

static void read_stream(FILE *stream, char *buffer, size_t capacity) {
    size_t got;
    fflush(stream);
    rewind(stream);
    got = fread(buffer, 1, capacity - 1, stream);
    buffer[got] = '\0';
}

/* Runs one tool command over the fixture; returns its status
   and captures both streams. mode is "fmt", "fmt-check", or
   "doc". */
static int run_tool(const char *mode, char *out, size_t out_capacity,
                    char *err, size_t err_capacity) {
    static char prog[] = "freya";
    static char fmt[] = "fmt";
    static char doc[] = "doc";
    static char check[] = "--check";
    char path[64];
    char *argv[4];
    int argc;
    int status;
    FILE *out_file = tmpfile();
    FILE *err_file = tmpfile();
    TEST_ASSERT_NOT_NULL(out_file);
    TEST_ASSERT_NOT_NULL(err_file);
    snprintf(path, sizeof path, "%s", fixture_path);
    argv[0] = prog;
    if (strcmp(mode, "doc") == 0) {
        argv[1] = doc;
        argv[2] = path;
        argc = 3;
        status = freya_doc_command(argc, argv, out_file, err_file);
    } else if (strcmp(mode, "fmt-check") == 0) {
        argv[1] = fmt;
        argv[2] = check;
        argv[3] = path;
        argc = 4;
        status = freya_fmt_command(argc, argv, out_file, err_file);
    } else {
        argv[1] = fmt;
        argv[2] = path;
        argc = 3;
        status = freya_fmt_command(argc, argv, out_file, err_file);
    }
    read_stream(out_file, out, out_capacity);
    read_stream(err_file, err, err_capacity);
    fclose(out_file);
    fclose(err_file);
    return status;
}

void test_regression_120_fmt_doc_parse_refusal(void) {
    char out[4096];
    char err[4096];
    char content[4096];
    const char *invalid =
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: integer = = 3\n"
        "END FUNCTION main\n";

    /* Syntax error: fmt refuses, file untouched. */
    write_fixture(invalid);
    TEST_ASSERT_EQUAL_INT(1, run_tool("fmt", out, sizeof out, err,
                                      sizeof err));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(err, "error["), err);
    read_fixture(content, sizeof content);
    TEST_ASSERT_EQUAL_STRING(invalid, content);

    /* --check is nonzero too, never a false green. */
    TEST_ASSERT_EQUAL_INT(1, run_tool("fmt-check", out, sizeof out,
                                      err, sizeof err));
    read_fixture(content, sizeof content);
    TEST_ASSERT_EQUAL_STRING(invalid, content);

    /* Garbage that lexes is not rewritten. */
    write_fixture("garbage @@@\n");
    TEST_ASSERT_EQUAL_INT(1, run_tool("fmt", out, sizeof out, err,
                                      sizeof err));
    read_fixture(content, sizeof content);
    TEST_ASSERT_EQUAL_STRING("garbage @@@\n", content);

    /* doc refuses and emits no page. */
    write_fixture(invalid);
    TEST_ASSERT_EQUAL_INT(1, run_tool("doc", out, sizeof out, err,
                                      sizeof err));
    TEST_ASSERT_EQUAL_STRING("", out);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(err, "error["), err);

    /* A type error with valid syntax still formats: parse is
       the gate, not the checker. Formatting is idempotent
       and --check then passes. */
    write_fixture("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"IMMUTABLE VALUE VARIABLE x: integer = \"three\"\n"
    	"print(x)\n"
    	"END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, run_tool("fmt", out, sizeof out, err,
                                      sizeof err));
    read_fixture(content, sizeof content);
    TEST_ASSERT_EQUAL_STRING(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: integer = \"three\"\n"
        "\n"
        "\tprint(x)\n"
        "END FUNCTION main\n",
        content);
    TEST_ASSERT_EQUAL_INT(0, run_tool("fmt-check", out, sizeof out,
                                      err, sizeof err));
    TEST_ASSERT_EQUAL_INT(0, run_tool("fmt", out, sizeof out, err,
                                      sizeof err));
    read_fixture(content, sizeof content);
    TEST_ASSERT_EQUAL_STRING(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: integer = \"three\"\n"
        "\n"
        "\tprint(x)\n"
        "END FUNCTION main\n",
        content);

    /* A valid file still documents. */
    write_fixture("COMMENT\n"
                  "DESCRIPTION\n"
                  "Adds one.\n"
                  "END DESCRIPTION\n"
                  "END COMMENT\n"
    	"PUBLIC FUNCTION add_one(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
    	"\tRETURN x + 1\n"
    	"END FUNCTION add_one\n");
    TEST_ASSERT_EQUAL_INT(0, run_tool("doc", out, sizeof out, err,
                                      sizeof err));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out, "add_one"), out);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out, "Adds one."), out);

    remove(fixture_path);
}
