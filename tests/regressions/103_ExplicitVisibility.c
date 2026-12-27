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
    fputs("import std::build from std as build\n\n"
          "public function targets(b: build::Builder) returns "
          "build::Graph:\n"
          "\tb.crate(\"lib\", root: \"lib.frey\")\n"
          "\tvariable app: build::Target = b.freya_test(\"app\", "
          "entry: \"main.frey\")\n"
          "\treturn b.graph([app])\nend\n",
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
        "public structure Point:\n"
        "\tpublic field x: integer\n"
        "\tprivate field y: integer\n"
        "end\n"
        "public function make_point(x: integer, y: integer) returns Point:\n"
        "\treturn new Point(x: x, y: y)\n"
        "end\n"
        "implement Point:\n"
        "\tprivate function secret(self: Point) returns integer:\n"
        "\t\treturn self.y\n"
        "\tend\n"
        "\tpublic function total(self: Point) returns integer:\n"
        "\t\treturn self.x + self.secret()\n"
        "\tend\n"
        "end\n"
        "public class Box:\n"
        "\tprivate field value: integer\n"
        "\tprivate constructor(value: integer)\n"
        "\tpublic static function make(value: integer) returns Box:\n"
        "\t\treturn new Box(value)\n"
        "\tend\n"
        "\tpublic function get(self: Self) returns integer:\n"
        "\t\treturn self.value\n"
        "\tend\n"
        "end\n"
        "private function helper() returns integer:\n"
        "\treturn 1\n"
        "end\n"
        "public function answer() returns integer:\n"
        "\treturn helper() + 41\n"
        "end\n";

    /* Missing visibility is an error at every site that
       carries the decision; there is no default to fall
       back to. */
    expect_error_contains(
        "function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "error[E0209]: a function declaration must declare "
        "'public' or 'private'");
    expect_error_contains(
        "structure Point:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "a structure declaration must declare");
    expect_error_contains(
        "private structure Point:\n"
        "\tx: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "a structure field must declare");
    expect_error_contains(
        "private class Box:\n"
        "\tvalue: integer\n"
        "\tpublic constructor(value: integer)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(new Box(1).value)\n"
        "end\n",
        "a class member must declare");
    expect_error_contains(
        "private class Box:\n"
        "\tprivate field value: integer\n"
        "\tconstructor(value: integer)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "a class member must declare");
    expect_error_contains(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "implement Point:\n"
        "\tfunction get(self: Point) returns integer:\n"
        "\t\treturn self.x\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "an implement method must declare");
    expect_error_contains(
        "import std::math from std as math\n"
        "use math::gcd\n"
        "private function main() returns void:\n"
        "\tprint(gcd(4, 6))\n"
        "end\n",
        "a use binding must declare");
    expect_error_contains(
        "public implement Point:\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "an implement block declares no visibility");
    expect_error_contains(
        "public private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "visibility is declared more than once");

    /* pub is an ordinary identifier, so a pub declaration is
       a plain parse error with no migration hint. */
    expect_error_contains(
        "pub function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "error[E0201]: expected an import");
    expect_error_contains(
        "private class Box:\n"
        "\tprivate field value: integer\n"
        "\tprivate init(value: integer)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "error[E0203]: the 'init' constructor spelling was "
        "removed");
    expect_error_contains(
        "private class Box:\n"
        "\tprivate field value: integer\n"
        "\tpub init(value: integer)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "error[");

    /* A trait is a public contract in both directions. */
    expect_error_contains(
        "private trait Named:\n"
        "\tprivate function name(self: Self) returns string\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "a trait method cannot be 'private'");
    expect_error_contains(
        "private trait Named:\n"
        "\tfunction name(self: Self) returns string\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "a trait method must declare");
    expect_error_contains(
        "private trait Named:\n"
        "\tpublic function name(self: Self) returns string\n"
        "end\n"
        "private structure Item:\n"
        "\tpublic field id: integer\n"
        "end\n"
        "implement Named for Item:\n"
        "\tprivate function name(self: Item) returns string:\n"
        "\t\treturn \"item\"\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "a trait implementation method cannot be 'private'");

    /* The explicit forms work: new Type(...) calls the
       public constructor, a private constructor is reachable
       from the class body, and private members work inside
       their scope. */
    expect_output_is(
        "private class Box:\n"
        "\tprivate field value: integer\n"
        "\tprivate constructor(value: integer)\n"
        "\tpublic static function make(value: integer) returns Box:\n"
        "\t\treturn new Box(value)\n"
        "\tend\n"
        "\tpublic function get(self: Self) returns integer:\n"
        "\t\treturn self.value\n"
        "\tend\n"
        "end\n"
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "\tprivate field y: integer\n"
        "end\n"
        "implement Point:\n"
        "\tprivate function secret(self: Point) returns integer:\n"
        "\t\treturn self.y\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable p: Point = new Point(x: 40, y: 2)\n"
        "\tprint(Box::make(p.x + p.secret()).get())\n"
        "end\n",
        "42\n");
    expect_error_contains(
        "private class Box:\n"
        "\tprivate field value: integer\n"
        "\tprivate constructor(value: integer)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(new Box(1).value)\n"
        "end\n",
        "private");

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
               "import lib from lib\n"
               "private function main() returns void:\n"
               "\tvariable p: lib::Point = lib::make_point(40, 2)\n"
               "\tprint(p.total() + lib::Box::make(0).get() + "
               "lib::answer())\n"
               "end\n",
               diagnostics, sizeof diagnostics));
    TEST_ASSERT_EQUAL_INT(
        1, check_with_lib(
               dir, lib,
               "import lib from lib\n"
               "private function main() returns void:\n"
               "\tvariable p: lib::Point = lib::make_point(40, 2)\n"
               "\tprint(p.y)\n"
               "end\n",
               diagnostics, sizeof diagnostics));
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(diagnostics, "private"), diagnostics);
    TEST_ASSERT_EQUAL_INT(
        1, check_with_lib(
               dir, lib,
               "import lib from lib\n"
               "private function main() returns void:\n"
               "\tvariable p: lib::Point = lib::make_point(40, 2)\n"
               "\tprint(p.secret())\n"
               "end\n",
               diagnostics, sizeof diagnostics));
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(diagnostics, "private"), diagnostics);
    TEST_ASSERT_EQUAL_INT(
        1, check_with_lib(
               dir, lib,
               "import lib from lib\n"
               "private function main() returns void:\n"
               "\tprint(new lib::Box(1).get())\n"
               "end\n",
               diagnostics, sizeof diagnostics));
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(diagnostics, "private"), diagnostics);
    TEST_ASSERT_EQUAL_INT(
        1, check_with_lib(
               dir, lib,
               "import lib from lib\n"
               "private function main() returns void:\n"
               "\tprint(lib::helper())\n"
               "end\n",
               diagnostics, sizeof diagnostics));
}
