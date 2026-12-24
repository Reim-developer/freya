#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void expect_output(const char *source, const char *output) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, result.output);
}

static void expect_error(const char *source, const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.diagnostics, needle),
                                 result.diagnostics);
}

static void test_c_library_calls(void) {
    expect_output(
        "private unsafe extern function labs(x: int) -> int from \"c\" "
        "symbol \"labs\"\n"
        "private unsafe extern function c_strlen(s: string) -> u64 from "
        "\"c\" symbol \"strlen\"\n"
        "private unsafe extern function c_sqrt(x: float) -> float from "
        "\"c\" symbol \"sqrt\"\n"
        "private function main() -> void:\n"
        "\tprint(unsafe labs(-42))\n"
        "\tprint(unsafe c_strlen(\"hello\"))\n"
        "\tprint(unsafe c_sqrt(16.0))\n"
        "end\n",
        "42\n5\n4\n");
}

static void test_pointer_primitives(void) {
    expect_output(
        "import std::ffi from std as ffi\n"
        "private function main() -> void:\n"
        "\tvar p: ptr = unsafe ffi::alloc(16)\n"
        "\tprint(ffi::is_null(p))\n"
        "\tprint(ffi::is_null(ffi::null()))\n"
        "\tunsafe ffi::write_int(p, 1234)\n"
        "\tprint(unsafe ffi::read_int(p))\n"
        "\tvar q: ptr = unsafe ffi::ptr_add(p, 8)\n"
        "\tunsafe ffi::write_float(q, 2.5)\n"
        "\tprint(unsafe ffi::read_float(q))\n"
        "\tunsafe ffi::write_byte(p, 65)\n"
        "\tprint(unsafe ffi::read_byte(p))\n"
        "\tunsafe ffi::free(p)\n"
        "end\n",
        "false\ntrue\n1234\n2.5\n65\n");
}

static void test_unsafe_boundary_required(void) {
    expect_error(
        "private unsafe extern function labs(x: int) -> int from \"c\" "
        "symbol \"labs\"\n"
        "private function main() -> void:\n"
        "\tprint(labs(-1))\n"
        "end\n",
        "unsafe");
    expect_error(
        "import std::ffi from std as ffi\n"
        "private function main() -> void:\n"
        "\tvar p: ptr = ffi::alloc(8)\n"
        "\tprint(ffi::is_null(p))\n"
        "end\n",
        "unsafe");
}

static void test_hostile_inputs_are_errors(void) {
    expect_error(
        "import std::ffi from std as ffi\n"
        "private function main() -> void:\n"
        "\tprint(unsafe ffi::read_int(ffi::null()))\n"
        "end\n",
        "null");
    expect_error(
        "import std::ffi from std as ffi\n"
        "private function main() -> void:\n"
        "\tvar p: ptr = unsafe ffi::alloc(-8)\n"
        "\tprint(ffi::is_null(p))\n"
        "end\n",
        "ffi::alloc");
    expect_error(
        "import std::ffi from std as ffi\n"
        "private function main() -> void:\n"
        "\tvar p: ptr = unsafe ffi::alloc(1099511627776)\n"
        "\tprint(ffi::is_null(p))\n"
        "end\n",
        "ffi::alloc");
    expect_error(
        "private unsafe extern function nope(x: int) -> int from \"c\" "
        "symbol \"freya_no_such_symbol_xyz\"\n"
        "private function main() -> void:\n"
        "\tprint(unsafe nope(1))\n"
        "end\n",
        "symbol");
    expect_error(
        "private unsafe extern function nope(x: int) -> int from "
        "\"libfreya_no_such_library_xyz\" symbol \"nope\"\n"
        "private function main() -> void:\n"
        "\tprint(unsafe nope(1))\n"
        "end\n",
        "library");
}

static void test_signature_rejections(void) {
    expect_error(
        "private struct Point:\n"
        "\tpublic x: int\n"
        "end\n"
        "private unsafe extern function f(p: Point) -> int from \"c\" "
        "symbol \"f\"\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "extern");
    expect_error(
        "private unsafe extern function f(a: float, b: float, c: float, "
        "d: float, e: float, g: float, h: float, i: float, "
        "j: float) -> float from \"c\" symbol \"f\"\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "float");
}

static void test_qsort_callback(void) {
    /* C calls back into Freya during the extern call. */
    expect_output(
        "import std::ffi from std as ffi\n"
        "private unsafe extern function c_qsort(base: ptr, count: u64, "
        "size: u64, compare: Function(ptr, ptr) -> int) -> void from "
        "\"c\" symbol \"qsort\"\n"
        "private function main() -> void:\n"
        "\tvar p: ptr = unsafe ffi::alloc(40)\n"
        "\tmutable var values: int[] = [5, 2, 9, 1, 7]\n"
        "\tfor i: int in 0..5:\n"
        "\t\tunsafe ffi::write_int("
        "unsafe ffi::ptr_add(p, i * 8), values[i])\n"
        "\tend\n"
        "\tunsafe c_qsort(p, u64(5), u64(8), anonymous function (a: ptr, b: ptr) -> int:\n"
        "\t\tvar x: int = unsafe ffi::read_int(a)\n"
        "\t\tvar y: int = unsafe ffi::read_int(b)\n"
        "\t\tif x < y:\n"
        "\t\t\treturn -1\n"
        "\t\tend\n"
        "\t\tif x > y:\n"
        "\t\t\treturn 1\n"
        "\t\tend\n"
        "\t\treturn 0\n"
        "\tend)\n"
        "\tfor i: int in 0..5:\n"
        "\t\tprint(unsafe ffi::read_int("
        "unsafe ffi::ptr_add(p, i * 8)))\n"
        "\tend\n"
        "\tunsafe ffi::free(p)\n"
        "end\n",
        "1\n2\n5\n7\n9\n");
}

static void test_callback_error_propagates(void) {
    /* The error surfaces as the extern call's error. It runs on
       a thread so the allocation can still be freed after the
       join reports the failure as a value. */
    expect_output(
        "import std::ffi from std as ffi\n"
        "private unsafe extern function c_qsort(base: ptr, count: u64, "
        "size: u64, compare: Function(ptr, ptr) -> int) -> void from "
        "\"c\" symbol \"qsort\"\n"
        "private function main() -> void:\n"
        "\tvar p: ptr = unsafe ffi::alloc(16)\n"
        "\tvar handle: JoinHandle<void> = thread_spawn("
        "anonymous function [capture p] () -> void:\n"
        "\t\tunsafe c_qsort(p, u64(2), u64(8), "
        "anonymous function (a: ptr, b: ptr) -> int:\n"
        "\t\t\tvar xs: int[] = [1]\n"
        "\t\t\treturn xs[9]\n"
        "\t\tend)\n"
        "\tend)\n"
        "\tmatch handle.join():\n"
        "\t\tOk(v):\n"
        "\t\t\tprint(\"ok\")\n"
        "\t\tend\n"
        "\t\tErr(e):\n"
        "\t\t\tprint(e)\n"
        "\t\tend\n"
        "\tend\n"
        "\tunsafe ffi::free(p)\n"
        "end\n",
        "array index 9 is out of bounds for length 1\n");
}

static void test_variadic_extern(void) {
#if defined(_WIN32)
    /* The Windows C runtime inlines sprintf; wsprintfA is an
       exported variadic function. It has no float format, so
       the tail stays integer and string. */
    expect_output(
        "import std::ffi from std as ffi\n"
        "private unsafe extern function wsprintf(buf: ptr, "
        "fmt: string, ...) -> i32 from \"user32.dll\" symbol "
        "\"wsprintfA\"\n"
        "private function main() -> void:\n"
        "\tvar buf: ptr = unsafe ffi::alloc(128)\n"
        "\tvar written: i32 = unsafe wsprintf(buf, "
        "\"%d %s %lld\", i32(42), \"freya\", 99)\n"
        "\tprint(written)\n"
        "\tprint(unsafe ffi::read_byte(buf))\n"
        "\tunsafe ffi::free(buf)\n"
        "end\n",
        "11\n52\n");
#else
    expect_output(
        "import std::ffi from std as ffi\n"
        "private unsafe extern function sprintf(buf: ptr, "
        "fmt: string, ...) -> i32 from \"c\" symbol \"sprintf\"\n"
        "private function main() -> void:\n"
        "\tvar buf: ptr = unsafe ffi::alloc(128)\n"
        "\tvar written: i32 = unsafe sprintf(buf, "
        "\"%d %s %.2f %lld\", i32(42), \"freya\", 1.5, 99)\n"
        "\tprint(written)\n"
        "\tprint(unsafe ffi::read_byte(buf))\n"
        "\tunsafe ffi::free(buf)\n"
        "end\n",
        "16\n52\n");
#endif
    expect_error(
        "import std::ffi from std as ffi\n"
        "private unsafe extern function sprintf(buf: ptr, "
        "fmt: string, ...) -> i32 from \"c\" symbol \"sprintf\"\n"
        "private function main() -> void:\n"
        "\tvar buf: ptr = unsafe ffi::alloc(8)\n"
        "\tprint(unsafe sprintf(buf, \"%d\", [1, 2]))\n"
        "end\n",
        "no C ABI mapping");
}

static void test_repr_c_struct_by_value(void) {
    expect_output(
        "private repr(c) struct DivResult:\n"
        "\tpublic quot: i32\n"
        "\tpublic rem: i32\n"
        "end\n"
        "private unsafe extern function c_div(numer: i32, denom: i32) "
        "-> DivResult from \"c\" symbol \"div\"\n"
        "private function main() -> void:\n"
        "\tvar d: DivResult = unsafe c_div(i32(17), i32(5))\n"
        "\tprint(d.quot)\n"
        "\tprint(d.rem)\n"
        "end\n",
        "3\n2\n");
#if !defined(_WIN32)
    /* ldiv_t is two longs: 16 bytes on POSIX, 8 on Windows. */
    expect_output(
        "private repr(c) struct LDivResult:\n"
        "\tpublic quot: int\n"
        "\tpublic rem: int\n"
        "end\n"
        "private unsafe extern function c_ldiv(numer: int, denom: int) "
        "-> LDivResult from \"c\" symbol \"ldiv\"\n"
        "private function main() -> void:\n"
        "\tvar l: LDivResult = unsafe c_ldiv(100, 7)\n"
        "\tprint(l.quot)\n"
        "\tprint(l.rem)\n"
        "end\n",
        "14\n2\n");
    /* A double complex is a struct of two doubles by value. */
    expect_output(
        "private repr(c) struct Complex:\n"
        "\tpublic re: float\n"
        "\tpublic im: float\n"
        "end\n"
        "private unsafe extern function c_carg(z: Complex) -> float "
#if defined(__APPLE__)
        "from \"libm.dylib\" symbol \"carg\"\n"
#else
        "from \"libm.so.6\" symbol \"carg\"\n"
#endif
        "private function main() -> void:\n"
        "\tvar z: Complex = Complex { re: 1.0, im: 0.0 }\n"
        "\tprint(unsafe c_carg(z))\n"
        "end\n",
        "0\n");
#endif
    expect_error(
        "private repr(c) struct Big:\n"
        "\tpublic a: int\n"
        "\tpublic b: int\n"
        "\tpublic c: int\n"
        "end\n"
        "private unsafe extern function f(x: Big) -> int from \"c\" "
        "symbol \"f\"\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "no C ABI mapping");
    expect_error(
        "private repr(c) struct Named:\n"
        "\tpublic name: string\n"
        "end\n"
        "private unsafe extern function f(x: Named) -> int from \"c\" "
        "symbol \"f\"\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "no C ABI mapping");
}

static void test_persistent_callback_handle(void) {
    expect_output(
        "import std::ffi from std as ffi\n"
        "private unsafe extern function c_qsort(base: ptr, count: u64, "
        "size: u64, compare: Function(ptr, ptr) -> int) -> void from "
        "\"c\" symbol \"qsort\"\n"
        "private function main() -> void:\n"
        "\tvar cmp: Callback<Function(ptr, ptr) -> int> = unsafe "
        "ffi::callback<Function(ptr, ptr) -> int>(anonymous function (a: ptr, b: ptr) -> int:\n"
        "\t\tvar x: int = unsafe ffi::read_int(a)\n"
        "\t\tvar y: int = unsafe ffi::read_int(b)\n"
        "\t\tif x < y:\n"
        "\t\t\treturn -1\n"
        "\t\tend\n"
        "\t\tif x > y:\n"
        "\t\t\treturn 1\n"
        "\t\tend\n"
        "\t\treturn 0\n"
        "\tend)\n"
        "\tprint(cmp.is_released())\n"
        "\tprint(ffi::is_null(unsafe cmp.ptr()))\n"
        "\tvar p: ptr = unsafe ffi::alloc(24)\n"
        "\tmutable var values: int[] = [3, 1, 2]\n"
        "\tfor i: int in 0..3:\n"
        "\t\tunsafe ffi::write_int("
        "unsafe ffi::ptr_add(p, i * 8), values[i])\n"
        "\tend\n"
        "\tunsafe c_qsort(p, u64(3), u64(8), cmp)\n"
        "\tfor i: int in 0..3:\n"
        "\t\tprint(unsafe ffi::read_int("
        "unsafe ffi::ptr_add(p, i * 8)))\n"
        "\tend\n"
        "\tprint(cmp.release())\n"
        "\tprint(cmp.release())\n"
        "\tprint(cmp.is_released())\n"
        "\tunsafe ffi::free(p)\n"
        "end\n",
        "false\nfalse\n1\n2\n3\ntrue\nfalse\ntrue\n");
    expect_error(
        "import std::ffi from std as ffi\n"
        "private function main() -> void:\n"
        "\tvar cb: Callback<Function() -> void> = ffi::callback<Function() -> void>("
        "anonymous function () -> void:\n"
        "\t\tprint(1)\n"
        "\tend)\n"
        "\tprint(cb.is_released())\n"
        "end\n",
        "unsafe");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_c_library_calls);
    RUN_TEST(test_pointer_primitives);
    RUN_TEST(test_unsafe_boundary_required);
    RUN_TEST(test_hostile_inputs_are_errors);
    RUN_TEST(test_signature_rejections);
    RUN_TEST(test_qsort_callback);
    RUN_TEST(test_callback_error_propagates);
    RUN_TEST(test_variadic_extern);
    RUN_TEST(test_repr_c_struct_by_value);
    RUN_TEST(test_persistent_callback_handle);
    return UNITY_END();
}
