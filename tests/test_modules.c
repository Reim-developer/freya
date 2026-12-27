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
#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/core.h"
#include "freya/loader.h"
#include "freya/package_store.h"
#include "freya/vm.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

typedef struct {
    int status;
    char output[4096];
    char diagnostics[4096];
    char disasm[8192];
} ModuleResult;

static char test_dir[256];

static int make_directory(const char *path) {
#if defined(_WIN32)
    return _mkdir(path);
#else
    return mkdir(path, 0700);
#endif
}

static void begin_case(void) {
    /* Unique-enough directory under the working directory; the
       tests never remove it, matching the previous mkdtemp
       behavior of leaving case directories behind. */
    static int counter;
#if defined(_WIN32)
    long pid = (long)GetCurrentProcessId();
#else
    long pid = (long)getpid();
#endif
    snprintf(test_dir, sizeof test_dir,
             "freya-modules-test-%ld-%ld-%d", pid,
             (long)time(NULL), counter++);
    TEST_ASSERT_EQUAL_INT(0, make_directory(test_dir));
}

/* Declares the crate tree for a case: build.frey at the case
   root with the given b.crate / b.public_module / b.module
   declaration lines. Imports resolve only through this tree
   (or the std crate); nothing resolves relative to the
   importing file. */
static void declare_crates(const char *declarations) {
    char buffer[2048];
    snprintf(buffer, sizeof buffer,
             "IMPORT std::build FROM std AS build\n"
             "PUBLIC FUNCTION targets(b: build::Builder) RETURNS build::Graph:\n"
             "%s\tVARIABLE app: build::Target = b.freya_test(\"app\", entry: \"main.frey\")\n"
             "\tRETURN b.graph(ARRAY app END)\n"
             "END FUNCTION targets\n",
             declarations);
    test_write_file_in(test_dir, "build.frey", buffer);
}

static ModuleResult run_entry(const char *relative) {
    ModuleResult result;
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaProgram program;
    char path[512];
    int status;
    memset(&result, 0, sizeof result);
    snprintf(path, sizeof path, "%s/%s", test_dir, relative);
    freya_diag_init(&diags);
    status = freya_load_program(arena, path, &program, &diags);
    if (status == 0) {
        freya_check(arena, &program, &diags);
    }
    if (status != 0 || freya_diag_has_errors(&diags)) {
        FILE *capture = tmpfile();
        long size;
        freya_diag_print(&diags, path, capture);
        fflush(capture);
        size = ftell(capture);
        rewind(capture);
        if (size > 0) {
            size_t want = (size_t)size < sizeof result.diagnostics - 1
                              ? (size_t)size
                              : sizeof result.diagnostics - 1;
            size_t got = fread(result.diagnostics, 1, want, capture);
            result.diagnostics[got] = '\0';
        }
        fclose(capture);
        result.status = status == 2 ? 2 : 1;
        freya_arena_free(arena);
        return result;
    }
    {
        FreyaCompiledProgram *compiled =
            freya_compile(arena, &program, &diags);
        FILE *capture;
        long size;
        TEST_ASSERT_NOT_NULL(compiled);
        capture = tmpfile();
        freya_disasm(compiled, capture);
        fflush(capture);
        size = ftell(capture);
        rewind(capture);
        if (size > 0) {
            size_t want = (size_t)size < sizeof result.disasm - 1
                              ? (size_t)size
                              : sizeof result.disasm - 1;
            size_t got = fread(result.disasm, 1, want, capture);
            result.disasm[got] = '\0';
        }
        fclose(capture);
        capture = tmpfile();
        result.status = freya_vm_run(arena, compiled, &diags, capture);
        fflush(capture);
        size = ftell(capture);
        rewind(capture);
        if (size > 0) {
            size_t want = (size_t)size < sizeof result.output - 1
                              ? (size_t)size
                              : sizeof result.output - 1;
            size_t got = fread(result.output, 1, want, capture);
            result.output[got] = '\0';
        }
        fclose(capture);
        freya_compiled_program_free(compiled);
    }
    if (freya_diag_has_errors(&diags)) {
        FILE *capture = tmpfile();
        long size;
        freya_diag_print(&diags, path, capture);
        fflush(capture);
        size = ftell(capture);
        rewind(capture);
        if (size > 0) {
            size_t want = (size_t)size < sizeof result.diagnostics - 1
                              ? (size_t)size
                              : sizeof result.diagnostics - 1;
            size_t got = fread(result.diagnostics, 1, want, capture);
            result.diagnostics[got] = '\0';
        }
        fclose(capture);
        result.status = 1;
    }
    freya_arena_free(arena);
    return result;
}

static size_t count_occurrences(const char *haystack, const char *needle) {
    size_t count = 0;
    const char *cursor = haystack;
    while ((cursor = strstr(cursor, needle)) != NULL) {
        count++;
        cursor += strlen(needle);
    }
    return count;
}

static void test_diamond_imports_share_one_module(void) {
    ModuleResult result;
    begin_case();
    test_make_dir_in(test_dir, "sub");
    declare_crates("\tb.crate(\"math\", root: \"math.frey\")\n"
                   "\tb.crate(\"left\", root: \"sub/left.frey\")\n"
                   "\tb.crate(\"right\", root: \"sub/right.frey\")\n");
    test_write_file_in(test_dir, "math.frey",
               "IMPORT std::typing FROM std AS typing\n"
               "PUBLIC GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
               "\tPUBLIC FIELD value: T\n"
               "END STRUCTURE Box\n"
               "PUBLIC GENERIC FUNCTION identity(value: T) WHERE T: typing::AnyType RETURNS T:\n"
               "\tRETURN value\n"
               "END FUNCTION identity\n"
               "PRIVATE FUNCTION secret() RETURNS integer:\n"
               "\tRETURN 99\n"
               "END FUNCTION secret\n"
               "PUBLIC FUNCTION add(a: integer, b: integer) RETURNS integer:\n"
               "\tRETURN a + b + secret() - 99\n"
               "END FUNCTION add\n");
    test_write_file_in(test_dir, "sub/left.frey",
               "IMPORT math FROM math\n"
               "PUBLIC FUNCTION left() RETURNS integer:\n"
               "\tRETURN math::add(1, 2)\n"
               "END FUNCTION left\n");
    test_write_file_in(test_dir, "sub/right.frey",
               "IMPORT math FROM math AS m\n"
               "PUBLIC FUNCTION right() RETURNS integer:\n"
               "\tRETURN m::identity OF integer(40)\n"
               "END FUNCTION right\n");
    test_write_file_in(test_dir, "main.frey",
               "IMPORT math FROM math\n"
               "IMPORT left FROM left\n"
               "IMPORT right FROM right\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tVARIABLE b: math::Box OF integer = NEW math::Box OF integer( value: left::left() + right::right() )\n"
               "\tprint(math::identity OF integer(b.value))\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("43\n", result.output);
    /* One instantiation however many aliases reach the module. */
    TEST_ASSERT_EQUAL_size_t(
        1, count_occurrences(result.disasm, "function math.identity OF integer"));
    TEST_ASSERT_NOT_NULL(strstr(result.disasm, "function left.left"));
}

static void test_private_declarations_are_hidden(void) {
    ModuleResult result;
    begin_case();
    declare_crates("\tb.crate(\"math\", root: \"math.frey\")\n");
    test_write_file_in(test_dir, "math.frey",
               "PRIVATE FUNCTION secret() RETURNS integer:\n"
               "\tRETURN 99\n"
               "END FUNCTION secret\n"
               "PRIVATE STRUCTURE Hidden:\n"
               "\tPUBLIC FIELD value: integer\n"
               "END STRUCTURE Hidden\n");
    test_write_file_in(test_dir, "main.frey",
               "IMPORT math FROM math\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(math::secret())\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "is private"));
    test_write_file_in(test_dir, "main.frey",
               "IMPORT math FROM math\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tVARIABLE h: math::Hidden = NEW math::Hidden(value: 1)\n"
               "\tprint(h.value)\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "is private"));
}

static void test_unqualified_imported_names_do_not_leak(void) {
    ModuleResult result;
    begin_case();
    declare_crates("\tb.crate(\"math\", root: \"math.frey\")\n");
    test_write_file_in(test_dir, "math.frey",
               "PUBLIC FUNCTION add(a: integer, b: integer) RETURNS integer:\n"
               "\tRETURN a + b\n"
               "END FUNCTION add\n");
    test_write_file_in(test_dir, "main.frey",
               "IMPORT math FROM math\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(add(1, 2))\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "unknown function 'add'"));
}

static void test_import_cycle_is_diagnosed(void) {
    ModuleResult result;
    begin_case();
    declare_crates("\tb.crate(\"a\", root: \"a.frey\")\n"
                   "\tb.crate(\"b\", root: \"b.frey\")\n");
    test_write_file_in(test_dir, "a.frey",
               "IMPORT b FROM b\n"
               "PUBLIC FUNCTION a() RETURNS integer:\n"
               "\tRETURN b::b()\n"
               "END FUNCTION a\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(a())\n"
               "END FUNCTION main\n");
    test_write_file_in(test_dir, "b.frey",
               "IMPORT a FROM a\n"
               "PUBLIC FUNCTION b() RETURNS integer:\n"
               "\tRETURN a::a()\n"
               "END FUNCTION b\n");
    result = run_entry("a.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "import cycle:"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "a.frey"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "b.frey"));
}

static void test_missing_import_is_diagnosed(void) {
    ModuleResult result;
    begin_case();
    test_write_file_in(test_dir, "main.frey",
               "IMPORT nope FROM nope\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(nope::f())\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "cannot find crate 'nope'"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "main.frey:1:"));
}

static void test_type_error_in_imported_module_blocks_execution(void) {
    ModuleResult result;
    begin_case();
    declare_crates("\tb.crate(\"bad\", root: \"bad.frey\")\n");
    test_write_file_in(test_dir, "bad.frey",
               "PUBLIC FUNCTION f() RETURNS integer:\n"
               "\tVARIABLE x: integer = \"nope\"\n"
               "\tRETURN x\n"
               "END FUNCTION f\n");
    test_write_file_in(test_dir, "main.frey",
               "IMPORT bad FROM bad\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(\"before\")\n"
               "\tprint(bad::f())\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "bad.frey:2:"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "expected integer, found string"));
}

static void test_imported_main_is_not_an_entry_point(void) {
    ModuleResult result;
    begin_case();
    declare_crates("\tb.crate(\"other\", root: \"other.frey\")\n");
    test_write_file_in(test_dir, "other.frey",
               "PUBLIC FUNCTION main() RETURNS void:\n"
               "\tprint(\"other\")\n"
               "END FUNCTION main\n");
    test_write_file_in(test_dir, "main.frey",
               "IMPORT other FROM other\n"
               "PRIVATE FUNCTION helper() RETURNS integer:\n"
               "\tRETURN 1\n"
               "END FUNCTION helper\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "no main function"));
}

static void test_duplicate_alias_and_string_import(void) {
    ModuleResult result;
    begin_case();
    declare_crates("\tb.crate(\"math\", root: \"math.frey\")\n");
    test_write_file_in(test_dir, "math.frey",
               "PUBLIC FUNCTION add(a: integer, b: integer) RETURNS integer:\n"
               "\tRETURN a + b\n"
               "END FUNCTION add\n");
    test_write_file_in(test_dir, "main.frey",
               "IMPORT math FROM math\n"
               "IMPORT math FROM math\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(math::add(1, 2))\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "imported twice"));
    /* One import binds the crate root under its own name. */
    test_write_file_in(test_dir, "main.frey",
               "IMPORT math FROM math\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(math::add(1, 2))\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("3\n", result.output);
    test_write_file_in(test_dir, "main.frey",
               "IMPORT \"math.txt\" AS math\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tDO NOTHING\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    /* A string is not an import path: plain error, with no
       suggested spelling. */
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "a string is not an import path"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "write 'import"));
}

static void write_lib(void) {
    test_write_file_in(test_dir, "lib.frey",
               "PUBLIC CONSTANT ANSWER: integer = 42\n"
               "PUBLIC FUNCTION add(a: integer, b: integer) RETURNS integer:\n"
               "\tRETURN a + b\n"
               "END FUNCTION add\n"
               "PRIVATE FUNCTION secret() RETURNS integer:\n"
               "\tRETURN 1\n"
               "END FUNCTION secret\n"
               "PUBLIC STRUCTURE Point:\n"
               "\tPUBLIC FIELD x: integer\n"
               "\tPUBLIC FIELD y: integer\n"
               "END STRUCTURE Point\n"
               "PUBLIC ENUMERATION Shape:\n"
               "\tCircle(float)\n"
               "\tDot\n"
               "END ENUMERATION Shape\n"
               "PUBLIC TYPE Meters = float\n");
}

static void test_use_and_pub_use_chain(void) {
    ModuleResult result;
    begin_case();
    declare_crates("\tb.crate(\"lib\", root: \"lib.frey\")\n"
                   "\tb.crate(\"mid\", root: \"mid.frey\")\n");
    write_lib();
    test_write_file_in(test_dir, "mid.frey",
               "IMPORT lib FROM lib\n"
               "PUBLIC USE lib::add\n"
               "PUBLIC USE lib::ANSWER\n"
               "PUBLIC USE lib::Point\n"
               "PUBLIC USE lib::Shape\n"
               "PUBLIC USE lib::Meters\n"
               "PRIVATE USE lib::add AS plus\n"
               "PUBLIC FUNCTION via_plus(a: integer, b: integer) RETURNS integer:\n"
               "\tRETURN plus(a, b)\n"
               "END FUNCTION via_plus\n");
    test_write_file_in(test_dir, "main.frey",
               "IMPORT mid FROM mid\n"
               "PRIVATE USE mid::add AS sum\n"
               "PRIVATE USE mid::Point\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(mid::add(1, 2))\n"
               "\tprint(sum(3, 4))\n"
               "\tprint(mid::ANSWER)\n"
               "\tVARIABLE p: Point = NEW Point(x: 1, y: 2)\n"
               "\tprint(p.x + p.y)\n"
               "\tVARIABLE s: mid::Shape = mid::Shape::Circle(2.0)\n"
               "\tMATCH s:\n"
               "\t\tCASE Circle(r):\n"
               "\t\t\tprint(r)\n"
               "\t\tEND\n"
               "\t\tCASE Dot:\n"
               "\t\t\tprint(0.0)\n"
               "\t\tEND\n"
               "\tEND\n"
               "\tVARIABLE d: mid::Meters = 1.5\n"
               "\tprint(d)\n"
               "\tprint(mid::via_plus(5, 6))\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("3\n7\n42\n3\n2\n1.5\n11\n",
                             result.output);
}

static void test_pub_use_private_rejected(void) {
    ModuleResult result;
    begin_case();
    declare_crates("\tb.crate(\"lib\", root: \"lib.frey\")\n"
                   "\tb.crate(\"mid\", root: \"mid.frey\")\n");
    write_lib();
    test_write_file_in(test_dir, "main.frey",
               "IMPORT lib FROM lib\n"
               "PUBLIC USE lib::secret\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(1)\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "private in module 'lib'; PUBLIC USE cannot re-export it"));
}

static void test_use_unknown_and_collision(void) {
    ModuleResult result;
    begin_case();
    declare_crates("\tb.crate(\"lib\", root: \"lib.frey\")\n"
                   "\tb.crate(\"mid\", root: \"mid.frey\")\n");
    write_lib();
    test_write_file_in(test_dir, "main.frey",
               "IMPORT lib FROM lib\n"
               "PRIVATE USE lib::nope\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(1)\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "has no declaration 'nope'"));
    test_write_file_in(test_dir, "main.frey",
               "IMPORT lib FROM lib\n"
               "PRIVATE USE lib::add\n"
               "PRIVATE FUNCTION add(a: integer, b: integer) RETURNS integer:\n"
               "\tRETURN a - b\n"
               "END FUNCTION add\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(add(1, 2))\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "collides"));
    test_write_file_in(test_dir, "main.frey",
               "PRIVATE USE lib::add\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(add(1, 2))\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "unknown module alias"));
}

static void test_plain_use_does_not_reexport(void) {
    ModuleResult result;
    begin_case();
    declare_crates("\tb.crate(\"lib\", root: \"lib.frey\")\n"
                   "\tb.crate(\"mid\", root: \"mid.frey\")\n");
    write_lib();
    test_write_file_in(test_dir, "mid.frey",
               "IMPORT lib FROM lib\n"
               "PRIVATE USE lib::add\n"
               "PUBLIC FUNCTION call(a: integer, b: integer) RETURNS integer:\n"
               "\tRETURN add(a, b)\n"
               "END FUNCTION call\n");
    test_write_file_in(test_dir, "main.frey",
               "IMPORT mid FROM mid\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(mid::add(1, 2))\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics,
               "error[E0903]: module 'mid' has no function "
               "or constant 'add'"));
}

static void test_glob_use_spread_import(void) {
    ModuleResult result;
    begin_case();
    declare_crates("\tb.crate(\"lib\", root: \"lib.frey\")\n"
                   "\tb.crate(\"mid\", root: \"mid.frey\")\n");
    write_lib();
    /* public use lib::* re-exports every public declaration;
       private use mid::* binds them all under their own names.
       The private secret is never bound. */
    test_write_file_in(test_dir, "mid.frey",
               "IMPORT lib FROM lib\n"
               "PUBLIC USE lib::*\n"
               "PUBLIC FUNCTION via(a: integer, b: integer) RETURNS integer:\n"
               "\tRETURN add(a, b)\n"
               "END FUNCTION via\n");
    test_write_file_in(test_dir, "main.frey",
               "IMPORT mid FROM mid\n"
               "PRIVATE USE mid::*\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(add(1, 2))\n"
               "\tprint(ANSWER)\n"
               "\tVARIABLE p: Point = NEW Point(x: 3, y: 4)\n"
               "\tprint(p.x + p.y)\n"
               "\tVARIABLE s: Shape = Shape::Dot\n"
               "\tMATCH s:\n"
               "\t\tCASE Circle(r):\n"
               "\t\t\tprint(r)\n"
               "\t\tEND\n"
               "\t\tCASE Dot:\n"
               "\t\t\tprint(0.0)\n"
               "\t\tEND\n"
               "\tEND\n"
               "\tVARIABLE d: Meters = 1.5\n"
               "\tprint(d)\n"
               "\tprint(mid::via(5, 6))\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("3\n42\n7\n0\n1.5\n11\n",
                             result.output);
    /* A private declaration is not spread-bound. */
    test_write_file_in(test_dir, "main.frey",
               "IMPORT lib FROM lib\n"
               "PRIVATE USE lib::*\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(secret())\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "unknown function 'secret'"));
    /* A spread-bound name colliding with an own declaration
       is the ordinary use collision. */
    test_write_file_in(test_dir, "main.frey",
               "IMPORT lib FROM lib\n"
               "PRIVATE USE lib::*\n"
               "PRIVATE FUNCTION add(a: integer, b: integer) RETURNS integer:\n"
               "\tRETURN a - b\n"
               "END FUNCTION add\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(add(1, 2))\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "collides"));
    /* An unknown alias and a renamed spread are diagnosed. */
    test_write_file_in(test_dir, "main.frey",
               "PRIVATE USE lib::*\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(1)\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "unknown module alias"));
    test_write_file_in(test_dir, "main.frey",
               "IMPORT lib FROM lib\n"
               "PRIVATE USE lib::* AS everything\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(1)\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "cannot be renamed"));
}

static void test_module_resolution_forms(void) {
    ModuleResult result;
    begin_case();
    declare_crates("\tb.crate(\"helper\", root: \"helper.frey\")\n");
    /* A typed companion merges into the declared module: one
       import reaches both files, and a second alias denotes
       the same module. */
    test_write_file_in(test_dir, "helper.frey",
               "PUBLIC FUNCTION answer() RETURNS integer:\n"
               "\tRETURN 40\n"
               "END FUNCTION answer\n");
    test_write_file_in(test_dir, "helper.typed.frey",
               "PUBLIC FUNCTION typed_answer() RETURNS integer:\n"
               "\tRETURN 2\n"
               "END FUNCTION typed_answer\n");
    test_write_file_in(test_dir, "main.frey",
               "IMPORT helper FROM helper\n"
               "IMPORT helper FROM helper AS again\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(helper::answer() + helper::typed_answer() +\n"
               "\t      again::answer())\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("82\n", result.output);

    /* A name defined in both merged files is ambiguous. */
    test_write_file_in(test_dir, "helper.typed.frey",
               "PUBLIC FUNCTION answer() RETURNS integer:\n"
               "\tRETURN 9\n"
               "END FUNCTION answer\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "defined in both"));

    /* mod.frey is a module only as an explicitly declared
       crate root file: a local crate declares its root over
       packages/greeter/mod.frey or local/mod.frey. No
       directory form is guessed from the import name. */
    begin_case();
    declare_crates(
        "\tb.crate(\"greeter\", root: \"packages/greeter/mod.frey\")\n"
        "\tb.crate(\"local\", root: \"local/mod.frey\")\n");
    test_make_dir_in(test_dir, "packages");
    test_make_dir_in(test_dir, "packages/greeter");
    test_write_file_in(test_dir, "packages/greeter/mod.frey",
               "PUBLIC FUNCTION bonus() RETURNS integer:\n"
               "\tRETURN 1\n"
               "END FUNCTION bonus\n");
    test_make_dir_in(test_dir, "local");
    test_write_file_in(test_dir, "local/mod.frey",
               "PUBLIC FUNCTION one() RETURNS integer:\n"
               "\tRETURN 1\n"
               "END FUNCTION one\n");
    test_write_file_in(test_dir, "main.frey",
               "IMPORT greeter FROM greeter\n"
               "IMPORT local FROM local\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(greeter::bonus() + local::one())\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("2\n", result.output);

    /* A file no declaration names is not part of the crate,
       however it is laid out beside the declared root, and
       an undeclared crate is unknown. */
    test_write_file_in(test_dir, "local/extra.frey",
               "PUBLIC FUNCTION extra() RETURNS integer:\n"
               "\tRETURN 9\n"
               "END FUNCTION extra\n");
    test_write_file_in(test_dir, "main.frey",
               "IMPORT local::extra FROM local\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tDO NOTHING\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "module 'local::extra' is not in the declared "
        "module tree"));
    test_write_file_in(test_dir, "main.frey",
               "IMPORT nope FROM nope\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tDO NOTHING\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "unknown crate 'nope'"));
}

static void test_alias_and_macro_name_collisions(void) {
    ModuleResult result;
    begin_case();
    declare_crates("\tb.crate(\"lib\", root: \"lib.frey\")\n"
                   "\tb.crate(\"mid\", root: \"mid.frey\")\n");
    write_lib();
    test_write_file_in(test_dir, "main.frey",
               "IMPORT lib FROM lib AS Point\n"
               "PRIVATE STRUCTURE Point:\n"
               "\tPUBLIC FIELD x: integer\n"
               "END STRUCTURE Point\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(1)\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "module alias 'Point' collides with a declaration"));
    test_write_file_in(test_dir, "main.frey",
               "PRIVATE CONSTANT ANSWER: integer = 42\n"
               "PRIVATE MACRO_RULES! ANSWER:\n"
               "\t() THEN { 1 }\n"
               "END MACRO_RULES ANSWER\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(ANSWER)\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "macro name collides with another declaration"));
}

/* A crate project: build.frey at the root declares the
   module tree explicitly, one declaration per node naming
   its file. The entry sits two directories deep; crate
   imports resolve through the tree, never relative to the
   entry file, and no lib.frey convention exists. */
static void write_crate_project(void) {
    test_make_dir_in(test_dir, "lib");
    test_make_dir_in(test_dir, "lib/core");
    test_make_dir_in(test_dir, "lib/core/net");
    test_make_dir_in(test_dir, "src");
    test_make_dir_in(test_dir, "src/deep");
    test_write_file_in(test_dir, "build.frey",
               "IMPORT std::build FROM std AS build\n"
               "PUBLIC FUNCTION targets(b: build::Builder) RETURNS build::Graph:\n"
               "\tb.crate(\"core\", root: \"lib/core.frey\")\n"
               "\tb.public_module(\"core::net\", files: ARRAY \"lib/core/net.frey\" END)\n"
               "\tb.public_module(\"core::net::http\", files: ARRAY \"lib/core/net/http.frey\" END)\n"
               "\tb.module(\"core::helper\", files: ARRAY \"lib/core/helper.frey\" END)\n"
               "\tVARIABLE app: build::Target = b.freya_test(\"app\", entry: \"src/deep/main.frey\")\n"
               "\tRETURN b.graph(ARRAY app END)\n"
               "END FUNCTION targets\n");
    test_write_file_in(test_dir, "lib/core.frey",
               "IMPORT core::helper FROM core AS helper\n"
               "PUBLIC CONSTANT ANSWER: integer = 42\n"
               "PUBLIC FUNCTION bonus() RETURNS integer:\n"
               "\tRETURN helper::bonus()\n"
               "END FUNCTION bonus\n");
    test_write_file_in(test_dir, "lib/core/helper.frey",
               "PUBLIC FUNCTION bonus() RETURNS integer:\n"
               "\tRETURN 1\n"
               "END FUNCTION bonus\n");
    test_write_file_in(test_dir, "lib/core/net.frey",
               "PUBLIC CONSTANT NET: integer = 7\n");
    test_write_file_in(test_dir, "lib/core/net/http.frey",
               "PUBLIC FUNCTION status() RETURNS integer:\n"
               "\tRETURN 200\n"
               "END FUNCTION status\n");
    test_write_file_in(test_dir, "lib/core/net/http.typed.frey",
               "PUBLIC FUNCTION typed_status() RETURNS integer:\n"
               "\tRETURN 1\n"
               "END FUNCTION typed_status\n");
}

static void test_crate_imports_resolve_through_build_tree(void) {
    ModuleResult result;
    begin_case();
    write_crate_project();
    test_write_file_in(test_dir, "src/deep/main.frey",
               "IMPORT core FROM core\n"
               "IMPORT core::net::http FROM core AS http\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(core::ANSWER + core::bonus() +\n"
               "\t      http::status() + http::typed_status() - 1)\n"
               "END FUNCTION main\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("243\n", result.output);

    /* The same module reached by two crate aliases is one
       module: its generic instantiation is shared, not
       duplicated. */
    test_write_file_in(test_dir, "lib/core.frey",
               "IMPORT std::typing FROM std AS typing\n"
               "PUBLIC GENERIC FUNCTION identity(value: T) WHERE T: typing::AnyType RETURNS T:\n"
               "\tRETURN value\n"
               "END FUNCTION identity\n");
    test_write_file_in(test_dir, "src/deep/main.frey",
               "IMPORT core FROM core\n"
               "IMPORT core FROM core AS again\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(core::identity OF integer(40) +\n"
               "\t      again::identity OF integer(2))\n"
               "END FUNCTION main\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\n", result.output);
    TEST_ASSERT_EQUAL_size_t(
        1, count_occurrences(result.disasm,
                             "function core.identity OF integer"));

    /* A string path does not bypass the tree: it is a plain
       error, with no suggested spelling. */
    test_write_file_in(test_dir, "src/deep/main.frey",
               "IMPORT \"../../lib/core\" AS relative\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(relative::identity OF integer(2))\n"
               "END FUNCTION main\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "a string is not an import path"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "write 'import"));
}

static void test_crate_import_diagnostics(void) {
    ModuleResult result;
    begin_case();
    write_crate_project();

    /* Unknown crate: the diagnostic lists the declared
       crates and the declaration to add. */
    test_write_file_in(test_dir, "src/deep/main.frey",
               "IMPORT nope FROM nope\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tDO NOTHING\n"
               "END FUNCTION main\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "unknown crate 'nope'"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "declared crates: core"));

    /* A submodule no declaration names is not in the tree,
       whether or not a file exists for it. */
    test_write_file_in(test_dir, "lib/core/net/extra.frey",
               "PUBLIC FUNCTION extra() RETURNS integer:\n"
               "\tRETURN 9\n"
               "END FUNCTION extra\n");
    test_write_file_in(test_dir, "src/deep/main.frey",
               "IMPORT core::net::extra FROM core AS extra\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tDO NOTHING\n"
               "END FUNCTION main\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "module 'core::net::extra' is not in the declared "
        "module tree"));

    /* A private module is importable only from inside the
       crate; the root reaches helper, an outside importer
       may not. */
    test_write_file_in(test_dir, "src/deep/main.frey",
               "IMPORT core::helper FROM core AS helper\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tDO NOTHING\n"
               "END FUNCTION main\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "module 'core::helper' is "
                                "private"));

    /* A mod.frey beside the declared module file is not
       guessed: the declared file is the module, exactly. */
    test_make_dir_in(test_dir, "lib/core/net/http");
    test_write_file_in(test_dir, "lib/core/net/http/mod.frey",
               "PUBLIC FUNCTION status() RETURNS integer:\n"
               "\tRETURN 201\n"
               "END FUNCTION status\n");
    test_write_file_in(test_dir, "src/deep/main.frey",
               "IMPORT core::net::http FROM core AS http\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(http::status())\n"
               "END FUNCTION main\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("200\n", result.output);

    /* A string import is a plain error, whether or not a
       file beside the importer would have matched it. */
    test_write_file_in(test_dir, "src/deep/main.frey",
               "IMPORT \"core/net/http\" AS http\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tDO NOTHING\n"
               "END FUNCTION main\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "a string is not an import path"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "write 'import"));
    test_make_dir_in(test_dir, "src/deep/core");
    test_make_dir_in(test_dir, "src/deep/core/net");
    test_write_file_in(test_dir, "src/deep/core/net/http.frey",
               "PUBLIC FUNCTION status() RETURNS integer:\n"
               "\tRETURN 500\n"
               "END FUNCTION status\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "a string is not an import path"));

    /* No build.frey anywhere above the importer. */
    begin_case();
    test_write_file_in(test_dir, "main.frey",
               "IMPORT core FROM core\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tDO NOTHING\n"
               "END FUNCTION main\n");
    result = run_entry("main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "cannot find crate 'core'"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "build.frey"));
}

static void write_build_tree(const char *declarations) {
    char buffer[2048];
    snprintf(buffer, sizeof buffer,
             "IMPORT std::build FROM std AS build\n"
             "PUBLIC FUNCTION targets(b: build::Builder) RETURNS build::Graph:\n"
             "%s\tVARIABLE app: build::Target = b.freya_test(\"app\", entry: \"src/deep/main.frey\")\n"
             "\tRETURN b.graph(ARRAY app END)\n"
             "END FUNCTION targets\n",
             declarations);
    test_write_file_in(test_dir, "build.frey", buffer);
}

static void test_build_tree_validation(void) {
    ModuleResult result;
    begin_case();
    write_crate_project();
    test_write_file_in(test_dir, "src/deep/main.frey",
               "IMPORT core FROM core\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(core::ANSWER)\n"
               "END FUNCTION main\n");

    /* A tree path denotes one file. */
    write_build_tree(
        "\tb.crate(\"core\", root: \"lib/core.frey\")\n"
        "\tb.crate(\"core\", root: \"lib/core/net.frey\")\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "module 'core' is declared "
                                "twice"));

    /* std is reserved for the standard library crate. */
    write_build_tree(
        "\tb.crate(\"std\", root: \"lib/core.frey\")\n"
        "\tb.crate(\"core\", root: \"lib/core.frey\")\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "crate name 'std' is reserved"));

    /* A declared file may not escape the project. */
    write_build_tree(
        "\tb.crate(\"core\", root: \"../core.frey\")\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "must be a module path inside "
                                "the project"));

    /* Every parent in the tree is declared explicitly. */
    write_build_tree(
        "\tb.crate(\"core\", root: \"lib/core.frey\")\n"
        "\tb.public_module(\"core::net::http\", files: ARRAY "
        "\"lib/core/net/http.frey\" END)\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "declares no parent"));

    /* Declarations are literals: the loader reads the tree
       without executing the build file. */
    write_build_tree(
        "\tVARIABLE root: string = \"lib/core.frey\"\n"
        "\tb.crate(\"core\", root: root)\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "must use string literals"));
}

static void test_nested_build_tree_and_crate_cycle(void) {
    ModuleResult result;
    begin_case();
    write_crate_project();

    /* An installed dependency with its own build.frey
       resolves through its declared tree in the
       FreyaPackages store: deps.frey declares it, freya.lock
       pins greeter 0.1.0, and the store entry holds the
       package. The consumer build.frey declares no crate
       over it, and its private helper stays private to the
       package while its root imports it. */
    test_make_dir_in(test_dir, "store");
    test_make_dir_in(test_dir, "store/greeter@0.1.0");
    test_make_dir_in(test_dir, "store/greeter@0.1.0/src");
    {
        char store_path[512];
        snprintf(store_path, sizeof store_path, "%s/store",
                 test_dir);
#if defined(_WIN32)
        _putenv_s("FREYA_PACKAGES", store_path);
#else
        setenv("FREYA_PACKAGES", store_path, 1);
#endif
    }
    write_build_tree(
        "\tb.crate(\"core\", root: \"lib/core.frey\")\n"
        "\tb.public_module(\"core::net\", files: ARRAY "
        "\"lib/core/net.frey\" END)\n"
        "\tb.public_module(\"core::net::http\", files: ARRAY "
        "\"lib/core/net/http.frey\" END)\n"
        "\tb.module(\"core::helper\", files: ARRAY "
        "\"lib/core/helper.frey\" END)\n");
    test_write_file_in(test_dir, "deps.frey",
               "IMPORT std::deps FROM std AS deps\n"
               "PUBLIC FUNCTION manifest(d: deps::Deps) RETURNS deps::Manifest:\n"
               "\td.package(\"app\", version: \"0.1.0\")\n"
               "\tVARIABLE greeter: deps::Dependency = d.git(\"greeter\", \"https://example.com/greeter.git\", tag: \"v0.1.0\")\n"
               "\tRETURN d.manifest(ARRAY greeter END)\n"
               "END FUNCTION manifest\n");
    test_write_file_in(test_dir, "store/greeter@0.1.0/build.frey",
               "IMPORT std::build FROM std AS build\n"
               "PUBLIC FUNCTION targets(b: build::Builder) RETURNS build::Graph:\n"
               "\tb.crate(\"greeter\", root: \"src/greeter.frey\")\n"
               "\tb.module(\"greeter::helper\", files: ARRAY \"src/helper.frey\" END)\n"
               "\tRETURN b.graph(ARRAY END)\n"
               "END FUNCTION targets\n");
    test_write_file_in(test_dir, "store/greeter@0.1.0/src/helper.frey",
               "PUBLIC FUNCTION bonus() RETURNS integer:\n"
               "\tRETURN 1\n"
               "END FUNCTION bonus\n");
    test_write_file_in(test_dir, "store/greeter@0.1.0/src/greeter.frey",
               "IMPORT greeter::helper FROM greeter AS helper\n"
               "EXPORT FUNCTION greet() RETURNS integer:\n"
               "\tRETURN 40 + helper::bonus()\n"
               "END FUNCTION greet\n");
    {
        /* The lock pins the store entry's real tree hash:
           the loader verifies it before reading any file
           in the entry, so a placeholder hash is a
           mismatch, not a fixture shortcut. */
        char entry_path[512];
        char hex[65];
        char lock_text[512];
        snprintf(entry_path, sizeof entry_path,
                 "%s/store/greeter@0.1.0", test_dir);
        TEST_ASSERT_TRUE(
            freya_package_tree_hash(entry_path, hex));
        snprintf(lock_text, sizeof lock_text,
                 "# Generated by freya pkg install. Do not "
                 "edit.\n"
                 "# name\tversion\tsource\thash\n"
                 "greeter\t0.1.0\tgit:https://example.com/"
                 "greeter.git@v0.1.0\tsha256:%s\n",
                 hex);
        test_write_file_in(test_dir, "freya.lock", lock_text);
    }
    test_write_file_in(test_dir, "src/deep/main.frey",
               "IMPORT greeter FROM greeter\n"
               "IMPORT core FROM core\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(greeter::greet() + core::ANSWER - 41)\n"
               "END FUNCTION main\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\n", result.output);
#if defined(_WIN32)
    _putenv_s("FREYA_PACKAGES", "");
#else
    unsetenv("FREYA_PACKAGES");
#endif

    /* A cycle across crates is diagnosed as a cycle: a's
       root imports b, and b's root imports a back. An
       import from inside a crate naming its own tree is
       not a cycle. */
    write_build_tree(
        "\tb.crate(\"a\", root: \"lib/a.frey\")\n"
        "\tb.crate(\"b\", root: \"lib/b.frey\")\n");
    test_write_file_in(test_dir, "lib/a.frey",
               "IMPORT b FROM b\n"
               "PUBLIC CONSTANT A: integer = 1\n");
    test_write_file_in(test_dir, "lib/b.frey",
               "IMPORT a FROM a\n"
               "PUBLIC CONSTANT B: integer = 2\n");
    test_write_file_in(test_dir, "src/deep/main.frey",
               "IMPORT a FROM a\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(a::A)\n"
               "END FUNCTION main\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "import cycle:"));
}

/* The three import forms over one declared tree: a full-path
   import binds no short name, an as import binds the alias,
   and uses binds one declaration directly. */
static void test_import_forms(void) {
    ModuleResult result;
    begin_case();
    write_crate_project();

    /* Full path: access is core::net::http::status, and the
       short name http is not bound. */
    test_write_file_in(test_dir, "src/deep/main.frey",
               "IMPORT core::net::http FROM core\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(core::net::http::status())\n"
               "END FUNCTION main\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("200\n", result.output);
    test_write_file_in(test_dir, "src/deep/main.frey",
               "IMPORT core::net::http FROM core\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(http::status())\n"
               "END FUNCTION main\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);

    /* Alias: access is http::status. */
    test_write_file_in(test_dir, "src/deep/main.frey",
               "IMPORT core::net::http FROM core AS http\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(http::status())\n"
               "END FUNCTION main\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("200\n", result.output);

    /* Uses: one declaration bound directly, from a submodule
       and from a crate root; the module name stays unbound. */
    test_write_file_in(test_dir, "src/deep/main.frey",
               "USES status FROM core::net::http\n"
               "USES ANSWER FROM core\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(status() + ANSWER - 42)\n"
               "END FUNCTION main\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("200\n", result.output);
    test_write_file_in(test_dir, "src/deep/main.frey",
               "USES status FROM core::net::http\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tprint(http::status())\n"
               "END FUNCTION main\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);

    /* Uses of an unknown declaration and of a private module
       are diagnosed by the full path. */
    test_write_file_in(test_dir, "src/deep/main.frey",
               "USES nope FROM core::net::http\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tDO NOTHING\n"
               "END FUNCTION main\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "module 'core::net::http' has no declaration 'nope'"));
    test_write_file_in(test_dir, "src/deep/main.frey",
               "USES bonus FROM core::helper\n"
               "PRIVATE FUNCTION main() RETURNS void:\n"
               "\tDO NOTHING\n"
               "END FUNCTION main\n");
    result = run_entry("src/deep/main.frey");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "module 'core::helper' is "
                                "private"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_diamond_imports_share_one_module);
    RUN_TEST(test_private_declarations_are_hidden);
    RUN_TEST(test_unqualified_imported_names_do_not_leak);
    RUN_TEST(test_import_cycle_is_diagnosed);
    RUN_TEST(test_missing_import_is_diagnosed);
    RUN_TEST(test_type_error_in_imported_module_blocks_execution);
    RUN_TEST(test_imported_main_is_not_an_entry_point);
    RUN_TEST(test_duplicate_alias_and_string_import);
    RUN_TEST(test_use_and_pub_use_chain);
    RUN_TEST(test_pub_use_private_rejected);
    RUN_TEST(test_use_unknown_and_collision);
    RUN_TEST(test_plain_use_does_not_reexport);
    RUN_TEST(test_glob_use_spread_import);
    RUN_TEST(test_module_resolution_forms);
    RUN_TEST(test_alias_and_macro_name_collisions);
    RUN_TEST(test_crate_imports_resolve_through_build_tree);
    RUN_TEST(test_crate_import_diagnostics);
    RUN_TEST(test_build_tree_validation);
    RUN_TEST(test_nested_build_tree_and_crate_cycle);
    RUN_TEST(test_import_forms);
    return UNITY_END();
}
