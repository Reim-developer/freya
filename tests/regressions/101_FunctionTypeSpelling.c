#include "../test_util.h"
#include "unity.h"

/* Regression: the function type was spelled fn(A) -> B, a
   lowercase keyword form unlike every other named type
   (Iterator<T>, Callback<F>, Map<K, V>), and the canonical
   type string carried the old spelling into diagnostics,
   reflect output, and embedding registration signatures.
   The type is now Function(A) -> B everywhere, Function is
   reserved in type position, and fn(A) -> B is diagnosed
   with the migration. */

static void expect_output(const char *source, const char *output) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, result.output);
}

static void expect_error(const char *source, const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.diagnostics, needle),
                                 result.diagnostics);
}

void test_regression_101_function_type_spelling(void) {
    /* Parameter, return, nested, array-of-functions, and
       generic-argument positions, plus the canonical string
       in reflect output. Function(int) -> int[] returns an
       array; (Function(int) -> int)[] is the array form. */
    expect_output(
        "import std::reflect from std as reflect\n"
        "private struct Handler:\n"
        "\tpublic f: Function(int) -> int\n"
        "end\n"
        "private function apply(f: Function(int) -> int, x: int) -> int:\n"
        "\treturn f(x)\n"
        "end\n"
        "private function make(total: int) -> Function(int) -> int:\n"
        "\treturn anonymous function [capture total] "
        "(x: int) -> int => x + total\n"
        "end\n"
        "private function pair(f: Function(int) -> int) -> int[]:\n"
        "\treturn [f(1), f(2)]\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar f: Function(int) -> int = make(40)\n"
        "\tvar outer: Function() -> Function(int) -> int = "
        "anonymous function [capture f] () -> "
        "Function(int) -> int => f\n"
        "\tvar fs: (Function(int) -> int)[] = [f, outer()]\n"
        "\tvar listed: Function(Function(int) -> int) -> int[] "
        "= pair\n"
        "\tprint(apply(fs[1], 2))\n"
        "\tprint(listed(f)[0])\n"
        "\tmatch reflect::type_info(\"Handler\"):\n"
        "\t\tSome(info):\n"
        "\t\t\tprint(info.fields[0].type_name)\n"
        "\t\tend\n"
        "\t\tNone:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "42\n41\nFunction(int) -> int\n");

    /* The FFI surface: Callback<Function(ptr, ptr) -> int>
       and ffi::callback<Function(ptr, ptr) -> int> accept the
       spelling inside nested generics, and an extern callback
       parameter is a Function type. */
    expect_output(
        "import std::ffi from std as ffi\n"
        "private unsafe extern function c_qsort(base: ptr, count: u64, "
        "size: u64, compare: Function(ptr, ptr) -> int) -> void "
        "from \"c\" symbol \"qsort\"\n"
        "private function main() -> void:\n"
        "\tvar cmp: Callback<Function(ptr, ptr) -> int> = "
        "unsafe ffi::callback<Function(ptr, ptr) -> int>("
        "anonymous function (a: ptr, b: ptr) -> int => 0)\n"
        "\tprint(cmp.release())\n"
        "end\n",
        "true\n");

    /* Concise files write the same type spelling when a type
       is written at all. */
    expect_output(
        "enable: concise;\n"
        "\n"
        "main = do\n"
        "\tvar f: Function(int) -> int = \\x -> x + 40\n"
        "\tprint $ f 2\n"
        "end\n",
        "42\n");

    /* A type mismatch names the canonical spelling. */
    expect_error(
        "private function main() -> void:\n"
        "\tvar f: Function(int) -> int = 1\n"
        "\tprint(f(2))\n"
        "end\n",
        "Function(int) -> int");

    /* The removed fn(A) -> B type spelling is an error whose
       diagnostic suggests Function(A) -> B, in explicit and
       concise files and inside generics. */
    expect_error(
        "private function main() -> void:\n"
        "\tvar f: fn(int) -> int = anonymous function "
        "(x: int) -> int => x + 1\n"
        "\tprint(f(2))\n"
        "end\n",
        "error[E0203]: the 'fn' function type spelling was "
        "removed; the type is spelled 'Function(A) -> B'");
    expect_error(
        "private function main() -> void:\n"
        "\tvar ch: Channel<fn(int) -> int> = "
        "Channel<fn(int) -> int>::unbounded()\n"
        "\tprint(1)\n"
        "end\n",
        "the 'fn' function type spelling was removed");
    expect_error(
        "enable: concise;\n"
        "\n"
        "main = do\n"
        "\tvar f: fn(int) -> int = \\x -> x + 40\n"
        "\tprint $ f 2\n"
        "end\n",
        "the 'fn' function type spelling was removed");

    /* Function is reserved in type position: bare, generic,
       qualified, and dyn uses do not resolve to a user type,
       and no declaration may take the name. */
    expect_error(
        "private function main() -> void:\n"
        "\tvar f: Function = 1\n"
        "\tprint(f)\n"
        "end\n",
        "'Function' is reserved for the function type");
    expect_error(
        "private function main() -> void:\n"
        "\tvar f: Function<int> = 1\n"
        "\tprint(f)\n"
        "end\n",
        "'Function' is reserved for the function type");
    expect_error(
        "private function main() -> void:\n"
        "\tvar f: dyn Function = 1\n"
        "\tprint(f)\n"
        "end\n",
        "'Function' is reserved for the function type");
    expect_error(
        "private struct Function:\n"
        "\tpublic x: int\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "struct name 'Function' collides");
    expect_error(
        "private enum Function:\n"
        "\tOnly\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "enum name 'Function' is reserved");
    expect_error(
        "private trait Function:\n"
        "\tpublic function show(self: Self) -> string\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "trait name 'Function' collides");
    expect_error(
        "private type Function = int\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "'Function' is reserved for the function type");
    expect_error(
        "private function identity<Function>(x: Function) -> Function:\n"
        "\treturn x\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(identity<int>(1))\n"
        "end\n",
        "reserved for the function type");
    expect_error(
        "private function apply<T: Function>(x: T) -> T:\n"
        "\treturn x\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(apply<int>(1))\n"
        "end\n",
        "'Function' is reserved for the function type");
}
