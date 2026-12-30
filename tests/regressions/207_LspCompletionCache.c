#define _POSIX_C_SOURCE 200809L

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "../test_util.h"
#include "freya/tools.h"
#include "unity.h"

/* Regression: general completion rebuilt its whole item
   list -- keyword, builtin, and every visible symbol of the
   file, deduplicated through an allocating set and emitted
   as fresh JSON -- on every request, so a 1600-function
   file paid the full rebuild for a list a body edit had
   not changed. The item list is now cached behind a
   fingerprint of the exact candidate sequence it was
   built from. The teeth are the stale guards below, driven
   through the real protocol: a rename, an added and a
   removed declaration, a signature change, an overlay edit
   in an imported file, and a member added to a structure
   must each be visible in the very next completion, and
   hover, definition, and diagnostics must track the same
   edits. A cache keyed by anything weaker than the
   candidate sequence -- the file version, the symbol
   count, the cursor alone -- fails one of these. */

static char test_dir[256];
static char root_uri[1024];
static char main_uri[1200];
static char lib_uri[1200];
static FILE *session_in;

static const char *LIB_V1 =
    "PUBLIC FUNCTION add(IMMUTABLE VALUE left: integer, IMMUTABLE VALUE right: integer) "
    "RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN left + right\n"
    "END FUNCTION add\n"
    "\n"
    "PUBLIC STRUCTURE Point:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
    "END STRUCTURE Point\n"
    "\n"
    "IMPLEMENT Point:\n"
    "\tPUBLIC FUNCTION norm2(IMMUTABLE VALUE SELF: Point) RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tRETURN SELF.x * SELF.x + SELF.y * SELF.y\n"
    "\tEND FUNCTION norm2\n"
    "END IMPLEMENT Point\n";

static const char *LIB_V2 =
    "PUBLIC FUNCTION add(IMMUTABLE VALUE left: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN left\n"
    "END FUNCTION add\n"
    "\n"
    "PUBLIC FUNCTION subtract(IMMUTABLE VALUE left: integer, IMMUTABLE VALUE right: integer) "
    "RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN left - right\n"
    "END FUNCTION subtract\n"
    "\n"
    "PUBLIC STRUCTURE Point:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD z: integer\n"
    "END STRUCTURE Point\n"
    "\n"
    "IMPLEMENT Point:\n"
    "\tPUBLIC FUNCTION norm2(IMMUTABLE VALUE SELF: Point) RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tRETURN SELF.x * SELF.x + SELF.y * SELF.y\n"
    "\tEND FUNCTION norm2\n"
    "END IMPLEMENT Point\n";

/* The completion cursor sits on the greet/salute call in
   main, after the local total is declared, so the general
   list must carry the helper, main, and the local. The
   qualified cursor sits after lib:: and the member cursor
   after point. -- each variant keeps those lines in place
   so one position serves every version. */
static const char *MAIN_V1 =
    "FROM lib IMPORT lib\n"
    "\n"
    "PRIVATE FUNCTION greet(IMMUTABLE VALUE name: string) RETURNS IMMUTABLE VALUE string:\n"
    "\tRETURN \"hi \" + name\n"
    "END FUNCTION greet\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE total: integer = lib::add(20, 22)\n"
    "\tIMMUTABLE VALUE VARIABLE point: lib::Point = NEW lib::Point(x: 3, y: 4)\n"
    "\tprint(greet(\"greet\"))\n"
    "\tprint(total + point.norm2())\n"
    "END FUNCTION main\n";

static const char *MAIN_V2 =
    "FROM lib IMPORT lib\n"
    "\n"
    "PRIVATE FUNCTION salute(IMMUTABLE VALUE name: string) RETURNS IMMUTABLE VALUE string:\n"
    "\tRETURN \"hi \" + name\n"
    "END FUNCTION salute\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE total: integer = lib::add(20, 22)\n"
    "\tIMMUTABLE VALUE VARIABLE point: lib::Point = NEW lib::Point(x: 3, y: 4)\n"
    "\tprint(salute(\"greet\"))\n"
    "\tprint(total + point.norm2())\n"
    "END FUNCTION main\n";

static const char *MAIN_V3 =
    "FROM lib IMPORT lib\n"
    "\n"
    "PRIVATE FUNCTION salute(IMMUTABLE VALUE name: string) RETURNS IMMUTABLE VALUE string:\n"
    "\tRETURN \"hi \" + name\n"
    "END FUNCTION salute\n"
    "\n"
    "PRIVATE FUNCTION extra(IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN value * 2\n"
    "END FUNCTION extra\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE total: integer = lib::add(20, 22)\n"
    "\tIMMUTABLE VALUE VARIABLE point: lib::Point = NEW lib::Point(x: 3, y: 4)\n"
    "\tprint(salute(\"greet\"))\n"
    "\tprint(total + point.norm2())\n"
    "END FUNCTION main\n";

static const char *MAIN_V4 =
    "FROM lib IMPORT lib\n"
    "\n"
    "PRIVATE FUNCTION salute(IMMUTABLE VALUE name: string) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN 7\n"
    "END FUNCTION salute\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE total: integer = lib::add(20)\n"
    "\tIMMUTABLE VALUE VARIABLE point: lib::Point = NEW lib::Point(x: 3, y: 4, z: 5)\n"
    "\tprint(salute(\"greet\"))\n"
    "\tprint(total + point.norm2())\n"
    "END FUNCTION main\n";

static const char *MAIN_BROKEN =
    "FROM lib IMPORT lib\n"
    "\n"
    "PRIVATE FUNCTION salute(IMMUTABLE VALUE name: string) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN 7\n"
    "END FUNCTION salute\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE total: string = lib::add(20)\n"
    "\tIMMUTABLE VALUE VARIABLE point: lib::Point = NEW lib::Point(x: 3, y: 4, z: 5)\n"
    "\tprint(salute(\"greet\"))\n"
    "\tprint(total + point.norm2())\n"
    "END FUNCTION main\n";

static void frame(const char *body) {
    fprintf(session_in, "Content-Length: %zu\r\n\r\n%s",
            strlen(body), body);
}

static void framef(const char *format, ...) {
    char body[16384];
    va_list args;
    va_start(args, format);
    vsnprintf(body, sizeof body, format, args);
    va_end(args);
    frame(body);
}

/* JSON-escapes text into out; the fixtures need only the
   quote, backslash, newline, and tab escapes. */
static void escape(const char *text, char *out, size_t size) {
    size_t at = 0;
    size_t i;
    for (i = 0; text[i] != '\0' && at + 3 < size; i++) {
        if (text[i] == '"' || text[i] == '\\') {
            out[at++] = '\\';
            out[at++] = text[i];
        } else if (text[i] == '\n') {
            out[at++] = '\\';
            out[at++] = 'n';
        } else if (text[i] == '\t') {
            out[at++] = '\\';
            out[at++] = 't';
        } else {
            out[at++] = text[i];
        }
    }
    out[at] = '\0';
}

static void open_doc(const char *uri, const char *text) {
    static char escaped[16384];
    escape(text, escaped, sizeof escaped);
    framef("{\"jsonrpc\":\"2.0\",\"method\":"
           "\"textDocument/didOpen\",\"params\":"
           "{\"textDocument\":{\"uri\":\"%s\","
           "\"languageId\":\"freya\",\"version\":1,"
           "\"text\":\"%s\"}}}",
           uri, escaped);
}

static void change_doc(const char *uri, int version,
                       const char *text) {
    static char escaped[16384];
    escape(text, escaped, sizeof escaped);
    framef("{\"jsonrpc\":\"2.0\",\"method\":"
           "\"textDocument/didChange\",\"params\":"
           "{\"textDocument\":{\"uri\":\"%s\",\"version\":%d},"
           "\"contentChanges\":[{\"text\":\"%s\"}]}}",
           uri, version, escaped);
}

/* Line and character of needle in text, plus offset. The
   fixtures are ASCII, so byte columns are the position. */
static void position_of(const char *text, const char *needle,
                        int offset, int *line, int *character) {
    const char *found = strstr(text, needle);
    const char *cursor = text;
    const char *line_start = text;
    TEST_ASSERT_NOT_NULL_MESSAGE(found, needle);
    *line = 0;
    while (cursor < found) {
        if (*cursor == '\n') {
            (*line)++;
            line_start = cursor + 1;
        }
        cursor++;
    }
    *character = (int)(found - line_start) + offset;
}

static void request_at(int id, const char *method,
                       const char *uri, const char *text,
                       const char *needle, int offset) {
    int line;
    int character;
    position_of(text, needle, offset, &line, &character);
    framef("{\"jsonrpc\":\"2.0\",\"id\":%d,\"method\":\"%s\","
           "\"params\":{\"textDocument\":{\"uri\":\"%s\"},"
           "\"position\":{\"line\":%d,\"character\":%d}}}",
           id, method, uri, line, character);
}

/* The response segment for one request id: from its id
   marker to the next response or notification marker. */
static const char *segment(const char *output, int id,
                           char *buffer, size_t size) {
    char marker[32];
    const char *start;
    const char *end;
    size_t length;
    snprintf(marker, sizeof marker, "\"id\":%d", id);
    start = strstr(output, marker);
    TEST_ASSERT_NOT_NULL_MESSAGE(start, marker);
    end = strstr(start + strlen(marker), "\"jsonrpc\"");
    length = end == NULL ? strlen(start)
                         : (size_t)(end - start);
    if (length >= size) {
        length = size - 1;
    }
    memcpy(buffer, start, length);
    buffer[length] = '\0';
    return buffer;
}

static void assert_contains(const char *haystack,
                            const char *needle) {
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(haystack, needle),
                                 needle);
}

static void assert_absent(const char *haystack,
                          const char *needle) {
    TEST_ASSERT_NULL_MESSAGE(strstr(haystack, needle), needle);
}

void test_regression_207_lsp_completion_cache(void) {
    static char output[1048576];
    static char seg[262144];
    FILE *out;
    FILE *err;
    long size;
    size_t got;
    int status;
#if defined(_WIN32)
    long pid = (long)GetCurrentProcessId();
#else
    long pid = (long)getpid();
#endif
    snprintf(test_dir, sizeof test_dir,
             "freya-regression-207-%ld-%ld", pid,
             (long)time(NULL));
#if defined(_WIN32)
    TEST_ASSERT_EQUAL_INT(0, _mkdir(test_dir));
#else
    TEST_ASSERT_EQUAL_INT(0, mkdir(test_dir, 0700));
#endif
    test_write_file_in(
        test_dir, "build.frey",
        "FROM std IMPORT build\n"
        "\n"
        "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE "
        "build::Graph:\n"
        "\tIMMUTABLE VALUE VARIABLE app: build::Target = "
        "b.freya_test(\"app\", entry: \"main.frey\")\n"
        "\tb.crate(\"lib\", root: \"lib.frey\")\n"
        "\tRETURN b.graph(ARRAY app END)\n"
        "END FUNCTION targets\n");
    test_write_file_in(test_dir, "lib.frey", LIB_V1);
    test_write_file_in(test_dir, "main.frey", MAIN_V1);
    {
        char cwd[512];
#if defined(_WIN32)
        TEST_ASSERT_NOT_NULL(_getcwd(cwd, sizeof cwd));
#else
        TEST_ASSERT_NOT_NULL(getcwd(cwd, sizeof cwd));
#endif
        /* A file URI carries forward slashes and, for a
           Windows drive path, the third slash:
           file:///C:/work/dir. The raw cwd would put
           backslashes and a drive colon where the server
           rightly reads a URI, not a path. */
        {
            size_t i;
            for (i = 0; cwd[i] != '\0'; i++) {
                if (cwd[i] == '\\') {
                    cwd[i] = '/';
                }
            }
        }
        snprintf(root_uri, sizeof root_uri, "file://%s%s/%s",
                 cwd[0] == '/' ? "" : "/", cwd, test_dir);
    }
    snprintf(main_uri, sizeof main_uri, "%s/main.frey", root_uri);
    snprintf(lib_uri, sizeof lib_uri, "%s/lib.frey", root_uri);

    session_in = tmpfile();
    out = tmpfile();
    err = tmpfile();
    TEST_ASSERT_NOT_NULL(session_in);
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(err);

    framef("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":"
           "\"initialize\",\"params\":{\"rootUri\":\"%s\","
           "\"capabilities\":{},\"initializationOptions\":"
           "{\"backgroundIndex\":false}}}",
           root_uri);
    frame("{\"jsonrpc\":\"2.0\",\"method\":\"initialized\","
          "\"params\":{}}");
    open_doc(lib_uri, LIB_V1);
    open_doc(main_uri, MAIN_V1);

    /* General completion, twice at the same cursor: the
       second answer is the cached list and must carry the
       same labels and details as the first. */
    request_at(10, "textDocument/completion", main_uri, MAIN_V1,
               "greet(\"greet\")", 2);
    request_at(11, "textDocument/completion", main_uri, MAIN_V1,
               "greet(\"greet\")", 2);
    /* Qualified and member completion before any edit. */
    request_at(12, "textDocument/completion", main_uri, MAIN_V1,
               "lib::add", 5);
    request_at(13, "textDocument/completion", main_uri, MAIN_V1,
               "point.norm2", 6);

    /* Rename the helper: the next general list names
       salute and no longer offers greet. */
    change_doc(main_uri, 2, MAIN_V2);
    request_at(20, "textDocument/completion", main_uri, MAIN_V2,
               "salute(\"greet\")", 2);
    request_at(21, "textDocument/hover", main_uri, MAIN_V2,
               "salute(\"greet\")", 2);
    request_at(22, "textDocument/definition", main_uri, MAIN_V2,
               "salute(\"greet\")", 2);

    /* Add a declaration, then remove it while changing a
       signature: each list is the new file's list. */
    change_doc(main_uri, 3, MAIN_V3);
    request_at(30, "textDocument/completion", main_uri, MAIN_V3,
               "salute(\"greet\")", 2);
    change_doc(main_uri, 4, MAIN_V4);
    request_at(31, "textDocument/completion", main_uri, MAIN_V4,
               "salute(\"greet\")", 2);

    /* Overlay edit in the imported file: qualified and
       member completion see the new signature, the new
       function, and the new field at once. MAIN_V4 already
       calls the one-argument add and builds Point with z,
       so it checks clean only against LIB_V2. */
    change_doc(lib_uri, 2, LIB_V2);
    request_at(40, "textDocument/completion", main_uri, MAIN_V4,
               "lib::add", 5);
    request_at(41, "textDocument/completion", main_uri, MAIN_V4,
               "point.norm2", 6);
    request_at(42, "textDocument/hover", main_uri, MAIN_V4,
               "lib::add", 6);

    /* A body error is diagnosed, and fixing it clears the
       diagnostics: the cache never freezes them. */
    change_doc(main_uri, 5, MAIN_BROKEN);
    request_at(50, "textDocument/hover", main_uri, MAIN_BROKEN,
               "salute(\"greet\")", 2);
    change_doc(main_uri, 6, MAIN_V4);
    request_at(51, "textDocument/completion", main_uri, MAIN_V4,
               "salute(\"greet\")", 2);

    frame("{\"jsonrpc\":\"2.0\",\"id\":99,\"method\":"
          "\"shutdown\",\"params\":null}");
    frame("{\"jsonrpc\":\"2.0\",\"method\":\"exit\","
          "\"params\":null}");
    rewind(session_in);
    status = freya_lsp_command(session_in, out, err);
    if (status == 2) {
        /* The tier-2 armv7 and riscv64 cross builds carry
           the explicit LSP stub (no C++ compiler for the
           target) and say so with E1105. That build has no
           completion to cache; every other platform runs
           the full session below. */
        static char err_text[512];
        size_t err_got;
        fflush(err);
        rewind(err);
        err_got = fread(err_text, 1, sizeof err_text - 1, err);
        err_text[err_got] = '\0';
        if (strstr(err_text, "E1105") != NULL) {
            fclose(session_in);
            fclose(out);
            fclose(err);
            TEST_IGNORE_MESSAGE(
                "language server unavailable in this build");
        }
    }
    TEST_ASSERT_EQUAL_INT(0, status);
    fflush(out);
    size = ftell(out);
    TEST_ASSERT_TRUE(size > 0 &&
                     size < (long)sizeof output - 1);
    rewind(out);
    got = fread(output, 1, (size_t)size, out);
    output[got] = '\0';
    fclose(session_in);
    fclose(out);
    fclose(err);

    segment(output, 10, seg, sizeof seg);
    assert_contains(seg, "\"label\":\"greet\"");
    assert_contains(seg, "\"label\":\"main\"");
    assert_contains(seg, "\"label\":\"total\"");
    assert_contains(seg, "RETURNS IMMUTABLE VALUE string");
    segment(output, 11, seg, sizeof seg);
    assert_contains(seg, "\"label\":\"greet\"");
    assert_contains(seg, "\"label\":\"total\"");

    segment(output, 12, seg, sizeof seg);
    assert_contains(seg, "\"label\":\"add\"");
    assert_contains(seg, "\"label\":\"Point\"");
    assert_absent(seg, "\"label\":\"subtract\"");
    segment(output, 13, seg, sizeof seg);
    assert_contains(seg, "\"label\":\"norm2\"");
    assert_contains(seg, "\"label\":\"x\"");
    assert_absent(seg, "\"label\":\"z\"");

    segment(output, 20, seg, sizeof seg);
    assert_contains(seg, "\"label\":\"salute\"");
    assert_absent(seg, "\"label\":\"greet\"");
    segment(output, 21, seg, sizeof seg);
    assert_contains(seg, "salute");
    segment(output, 22, seg, sizeof seg);
    assert_contains(seg, "main.frey");

    segment(output, 30, seg, sizeof seg);
    assert_contains(seg, "\"label\":\"extra\"");
    segment(output, 31, seg, sizeof seg);
    assert_absent(seg, "\"label\":\"extra\"");
    assert_contains(seg, "\"label\":\"salute\"");
    assert_contains(seg, "RETURNS IMMUTABLE VALUE integer");

    segment(output, 40, seg, sizeof seg);
    assert_contains(seg, "\"label\":\"subtract\"");
    assert_contains(seg, "\"label\":\"add\"");
    segment(output, 41, seg, sizeof seg);
    assert_contains(seg, "\"label\":\"z\"");
    assert_contains(seg, "\"label\":\"norm2\"");
    segment(output, 42, seg, sizeof seg);
    assert_contains(seg, "add");

    /* The broken version publishes a diagnostic naming the
       entry file; the fixed version publishes an empty
       list after it. */
    {
        const char *broken = strstr(output, "\"version\":5");
        const char *fixed;
        TEST_ASSERT_NOT_NULL(broken);
        assert_contains(broken, "\"severity\":1");
        fixed = strstr(broken, "\"version\":6");
        TEST_ASSERT_NOT_NULL(fixed);
        assert_contains(fixed, "\"diagnostics\":[]");
    }
    segment(output, 51, seg, sizeof seg);
    assert_contains(seg, "\"label\":\"salute\"");
    assert_absent(seg, "\"label\":\"greet\"");
}
