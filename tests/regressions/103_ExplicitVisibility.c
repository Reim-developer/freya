#define _POSIX_C_SOURCE 200809L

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

#include "unity.h"
#include "../test_util.h"

/* Regression: visibility used to be spelled 'pub' with a
   different implicit default per declaration kind, and a
   class constructor was declared 'init'. Every declaration
   that carries a visibility decision now writes 'public' or
   'private' explicitly, a constructor is declared
   'constructor(...)' and called with 'new Type(...)', and
   'private' is the smallest enclosing scope: the
   declaring module for top-level declarations, struct
   fields, and inherent implement methods, and the class body for
   class members. A trait is a public contract, so trait and
   trait-implementation methods must be public. */

static void expect_error_contains(const char *source,
                                  const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status, source);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle), result.diagnostics);
}

static void expect_output_is(const char *source,
                             const char *expected) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, result.output);
}

/* Load an entry program that imports the declared lib crate
   from a directory holding the given lib.frey, and render
   its diagnostics. */
static int check_with_lib(const char *dir, const char *lib_source,
                          const char *entry_source,
                          char *diagnostics, size_t capacity) {
    char path[512];
    FILE *file;
    FreyaArena *arena;
    FreyaDiagList diags;
    FreyaProgram program;
    int status;

    snprintf(path, sizeof path, "%s/lib.frey", dir);
    file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(file);
    fputs(lib_source, file);
    fclose(file);

    snprintf(path, sizeof path, "%s/build.frey", dir);
    file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(file);
    fputs("FROM std IMPORT build\n"
    	"\n"
    	"PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
    	"\tb.crate(\"lib\", root: \"lib.frey\")\n"
    	"\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"main.frey\")\n"
    	"\tRETURN b.graph(ARRAY app END)\n"
    	"END FUNCTION targets\n",
          file);
    fclose(file);

    arena = freya_arena_new();
    freya_diag_init(&diags);
    snprintf(path, sizeof path, "%s/main.frey", dir);
    status = freya_load_program_source(
        arena, path, entry_source, strlen(entry_source), &program,
        &diags);
    if (status == 0 && !freya_diag_has_errors(&diags)) {
        freya_check(arena, &program, &diags);
    }
    status = freya_diag_has_errors(&diags) ? 1 : 0;
    if (diagnostics != NULL && capacity > 0) {
        FILE *capture = tmpfile();
        long size;
        diagnostics[0] = '\0';
        freya_diag_print(&diags, path, capture);
        fflush(capture);
        size = ftell(capture);
        rewind(capture);
        if (size > 0) {
            size_t want = (size_t)size < capacity - 1
                              ? (size_t)size
                              : capacity - 1;
            size_t got = fread(diagnostics, 1, want, capture);
            diagnostics[got] = '\0';
        }
        fclose(capture);
    }
    freya_arena_free(arena);
    return status;
}

void test_regression_103_explicit_visibility(void) {
    char dir[256];
    char diagnostics[4096];
    long pid;
    const char *lib =
        "PUBLIC STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "PUBLIC FUNCTION make_point(IMMUTABLE VALUE x: integer, IMMUTABLE VALUE y: integer) RETURNS IMMUTABLE VALUE Point:\n"
        "\tRETURN NEW Point(x: x, y: y)\n"
        "END FUNCTION make_point\n"
        "IMPLEMENT Point:\n"
        "\tPRIVATE FUNCTION secret(IMMUTABLE VALUE SELF: Point) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.y\n"
        "\tEND FUNCTION secret\n"
        "\tPUBLIC FUNCTION total(IMMUTABLE VALUE SELF: Point) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.x + SELF.secret()\n"
        "\tEND FUNCTION total\n"
        "END IMPLEMENT Point\n"
        "PUBLIC CLASS Box:\n"
        "\tPRIVATE MUTABLE VALUE FIELD value: integer\n"
        "\tPRIVATE CONSTRUCTOR(IMMUTABLE VALUE value: integer):\n"
        "\t\tBIND value TO SELF.value\n"
        "\tEND CONSTRUCTOR\n"
        "\tPUBLIC STATIC FUNCTION make(IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE Box:\n"
        "\t\tRETURN NEW Box(value)\n"
        "\tEND FUNCTION make\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION get\n"
        "END CLASS Box\n"
        "PRIVATE FUNCTION helper() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION helper\n"
        "PUBLIC FUNCTION answer() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN helper() + 41\n"
        "END FUNCTION answer\n";

    /* Missing visibility is an error at every site that
       carries the decision; there is no default to fall
       back to. */
    expect_error_contains(
        "FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "error[E0209]: a function declaration must declare "
        "'PRIVATE', 'PUBLIC', or 'EXPORT'");
    expect_error_contains(
        "STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "a structure declaration must declare");
    expect_error_contains(
        "PRIVATE STRUCTURE Point:\n"
        "\tx: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "a structure field must declare");
    expect_error_contains(
        "PRIVATE CLASS Box:\n"
        "\tvalue: integer\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE value: integer):\n"
        "\t\tBIND value TO SELF.value\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS Box\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(NEW Box(1).value)\n"
        "END FUNCTION main\n",
        "a class member must declare");
    expect_error_contains(
        "PRIVATE CLASS Box:\n"
        "\tPRIVATE MUTABLE VALUE FIELD value: integer\n"
        "\tCONSTRUCTOR(IMMUTABLE VALUE value: integer):\n"
        "\t\tBIND value TO SELF.value\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS Box\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "a class member must declare");
    expect_error_contains(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Point\n"
        "IMPLEMENT Point:\n"
        "\tFUNCTION get(IMMUTABLE VALUE SELF: Point) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.x\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "an implement method must declare");
    /* An import binds locally bare or PRIVATE; only a
       re-export declares PUBLIC or EXPORT. */
    expect_output_is(
        "FROM std::math IMPORT gcd\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(gcd(4, 6))\n"
        "END FUNCTION main\n",
        "2\n");
    expect_error_contains(
        "PUBLIC IMPLEMENT Point:\n"
        "END IMPLEMENT Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "an implement block declares no visibility");
    expect_error_contains(
        "PUBLIC PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "visibility is declared more than once");

    /* pub is an ordinary identifier, so a pub declaration is
       a plain parse error with no migration hint. */
    expect_error_contains(
        "pub FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "error[E0201]: expected an import");
    expect_error_contains(
        "PRIVATE CLASS Box:\n"
        "\tPRIVATE MUTABLE VALUE FIELD value: integer\n"
        "\tPRIVATE init(value: integer)\n"
        "END CLASS Box\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "expected 'FIELD' before the field name");
    expect_error_contains(
        "PRIVATE CLASS Box:\n"
        "\tPRIVATE MUTABLE VALUE FIELD value: integer\n"
        "\tpub init(value: integer)\n"
        "END CLASS Box\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "error[");

    /* A trait is a public contract in both directions. */
    expect_error_contains(
        "PRIVATE TRAIT Named:\n"
        "\tPRIVATE FUNCTION name(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Named\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "a trait method cannot be 'PRIVATE'");
    expect_error_contains(
        "PRIVATE TRAIT Named:\n"
        "\tFUNCTION name(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Named\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "a trait method must declare");
    expect_error_contains(
        "PRIVATE TRAIT Named:\n"
        "\tPUBLIC FUNCTION name(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Named\n"
        "PRIVATE STRUCTURE Item:\n"
        "\tPUBLIC MUTABLE VALUE FIELD id: integer\n"
        "END STRUCTURE Item\n"
        "IMPLEMENT Named FOR Item:\n"
        "\tPRIVATE FUNCTION name(IMMUTABLE VALUE SELF: Item) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"item\"\n"
        "\tEND FUNCTION name\n"
        "END IMPLEMENT Item\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "a trait implementation method cannot be 'PRIVATE'");

    /* The explicit forms work: new Type(...) calls the
       public constructor, a private constructor is reachable
       from the class body, and private members work inside
       their scope. */
    expect_output_is(
        "PRIVATE CLASS Box:\n"
        "\tPRIVATE MUTABLE VALUE FIELD value: integer\n"
        "\tPRIVATE CONSTRUCTOR(IMMUTABLE VALUE value: integer):\n"
        "\t\tBIND value TO SELF.value\n"
        "\tEND CONSTRUCTOR\n"
        "\tPUBLIC STATIC FUNCTION make(IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE Box:\n"
        "\t\tRETURN NEW Box(value)\n"
        "\tEND FUNCTION make\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION get\n"
        "END CLASS Box\n"
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "IMPLEMENT Point:\n"
        "\tPRIVATE FUNCTION secret(IMMUTABLE VALUE SELF: Point) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.y\n"
        "\tEND FUNCTION secret\n"
        "END IMPLEMENT Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE p: Point = NEW Point(x: 40, y: 2)\n"
        "\tprint(Box::make(p.x + p.secret()).get())\n"
        "END FUNCTION main\n",
        "42\n");
    expect_error_contains(
        "PRIVATE CLASS Box:\n"
        "\tPRIVATE MUTABLE VALUE FIELD value: integer\n"
        "\tPRIVATE CONSTRUCTOR(IMMUTABLE VALUE value: integer):\n"
        "\t\tBIND value TO SELF.value\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS Box\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(NEW Box(1).value)\n"
        "END FUNCTION main\n",
        "is private");

    /* Cross-module: a private struct field, a private
       inherent implement method, a private constructor, and a
       private top-level function are all refused, while the
       public surface of the same module works. */
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    snprintf(dir, sizeof dir, "freya-regression-103-%ld-%ld", pid,
             (long)time(NULL));
#if defined(_WIN32)
    TEST_ASSERT_EQUAL_INT(0, _mkdir(dir));
#else
    TEST_ASSERT_EQUAL_INT(0, mkdir(dir, 0700));
#endif
    TEST_ASSERT_EQUAL_INT(
        0, check_with_lib(
               dir, lib,
               "FROM lib IMPORT lib\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
               "\tIMMUTABLE VALUE VARIABLE p: lib::Point = lib::make_point(40, 2)\n"
               "\tprint(p.total() + lib::Box::make(0).get() + lib::answer())\n"
               "END FUNCTION main\n",
               diagnostics, sizeof diagnostics));
    TEST_ASSERT_EQUAL_INT(
        1, check_with_lib(
               dir, lib,
               "FROM lib IMPORT lib\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
               "\tIMMUTABLE VALUE VARIABLE p: lib::Point = lib::make_point(40, 2)\n"
               "\tprint(p.y)\n"
               "END FUNCTION main\n",
               diagnostics, sizeof diagnostics));
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(diagnostics, "is private"), diagnostics);
    TEST_ASSERT_EQUAL_INT(
        1, check_with_lib(
               dir, lib,
               "FROM lib IMPORT lib\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
               "\tIMMUTABLE VALUE VARIABLE p: lib::Point = lib::make_point(40, 2)\n"
               "\tprint(p.secret())\n"
               "END FUNCTION main\n",
               diagnostics, sizeof diagnostics));
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(diagnostics, "is private"), diagnostics);
    TEST_ASSERT_EQUAL_INT(
        1, check_with_lib(
               dir, lib,
               "FROM lib IMPORT lib\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
               "\tprint(NEW lib::Box(1).get())\n"
               "END FUNCTION main\n",
               diagnostics, sizeof diagnostics));
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(diagnostics, "is private"), diagnostics);
    TEST_ASSERT_EQUAL_INT(
        1, check_with_lib(
               dir, lib,
               "FROM lib IMPORT lib\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
               "\tprint(lib::helper())\n"
               "END FUNCTION main\n",
               diagnostics, sizeof diagnostics));
}
