#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void test_c_library_calls(void) {
    expect_output(
        "PRIVATE UNSAFE FOREIGN FUNCTION labs(x: integer) RETURNS integer FROM LIBRARY \"c\" SYMBOL \"labs\"\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION c_strlen(s: string) RETURNS u64 FROM LIBRARY \"c\" SYMBOL \"strlen\"\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION c_sqrt(x: float) RETURNS float FROM LIBRARY \"c\" SYMBOL \"sqrt\"\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(UNSAFE labs(-42))\n"
        "\tprint(UNSAFE c_strlen(\"hello\"))\n"
        "\tprint(UNSAFE c_sqrt(16.0))\n"
        "END FUNCTION main\n",
        "42\n5\n4\n");
}

static void test_pointer_primitives(void) {
    expect_output(
        "IMPORT std::ffi FROM std AS ffi\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE p: pointer = UNSAFE ffi::alloc(16)\n"
        "\tprint(ffi::is_null(p))\n"
        "\tprint(ffi::is_null(ffi::null()))\n"
        "\tUNSAFE ffi::write_integer(p, 1234)\n"
        "\tprint(UNSAFE ffi::read_integer(p))\n"
        "\tVARIABLE q: pointer = UNSAFE ffi::pointer_add(p, 8)\n"
        "\tUNSAFE ffi::write_float(q, 2.5)\n"
        "\tprint(UNSAFE ffi::read_float(q))\n"
        "\tUNSAFE ffi::write_byte(p, 65)\n"
        "\tprint(UNSAFE ffi::read_byte(p))\n"
        "\tUNSAFE ffi::free(p)\n"
        "END FUNCTION main\n",
        "false\ntrue\n1234\n2.5\n65\n");
}

static void test_unsafe_boundary_required(void) {
    expect_error(
        "PRIVATE UNSAFE FOREIGN FUNCTION labs(x: integer) RETURNS integer FROM LIBRARY \"c\" SYMBOL \"labs\"\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(labs(-1))\n"
        "END FUNCTION main\n",
        "unsafe");
    expect_error(
        "IMPORT std::ffi FROM std AS ffi\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE p: pointer = ffi::alloc(8)\n"
        "\tprint(ffi::is_null(p))\n"
        "END FUNCTION main\n",
        "unsafe");
}

static void test_hostile_inputs_are_errors(void) {
    expect_error(
        "IMPORT std::ffi FROM std AS ffi\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(UNSAFE ffi::read_integer(ffi::null()))\n"
        "END FUNCTION main\n",
        "null");
    expect_error(
        "IMPORT std::ffi FROM std AS ffi\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE p: pointer = UNSAFE ffi::alloc(-8)\n"
        "\tprint(ffi::is_null(p))\n"
        "END FUNCTION main\n",
        "ffi::alloc");
    expect_error(
        "IMPORT std::ffi FROM std AS ffi\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE p: pointer = UNSAFE ffi::alloc(1099511627776)\n"
        "\tprint(ffi::is_null(p))\n"
        "END FUNCTION main\n",
        "ffi::alloc");
    expect_error(
        "PRIVATE UNSAFE FOREIGN FUNCTION nope(x: integer) RETURNS integer FROM LIBRARY \"c\" SYMBOL \"freya_no_such_symbol_xyz\"\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(UNSAFE nope(1))\n"
        "END FUNCTION main\n",
        "symbol");
    expect_error(
        "PRIVATE UNSAFE FOREIGN FUNCTION nope(x: integer) RETURNS integer FROM LIBRARY \"libfreya_no_such_library_xyz\" SYMBOL \"nope\"\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(UNSAFE nope(1))\n"
        "END FUNCTION main\n",
        "library");
}

static void test_signature_rejections(void) {
    expect_error(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION f(p: Point) RETURNS integer FROM LIBRARY \"c\" SYMBOL \"f\"\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "foreign");
    expect_error(
        "PRIVATE UNSAFE FOREIGN FUNCTION f(a: float, b: float, c: float, d: float, e: float, g: float, h: float, i: float, j: float) RETURNS float FROM LIBRARY \"c\" SYMBOL \"f\"\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "float");
}

static void test_qsort_callback(void) {
    /* C calls back into Freya during the extern call. */
    expect_output(
        "IMPORT std::ffi FROM std AS ffi\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION c_qsort(base: pointer, count: u64, size: u64, compare: Function(pointer, pointer) RETURNS integer) RETURNS void FROM LIBRARY \"c\" SYMBOL \"qsort\"\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE p: pointer = UNSAFE ffi::alloc(40)\n"
        "\tMUTABLE VARIABLE values: ARRAY OF integer = ARRAY 5, 2, 9, 1, 7 END\n"
        "\tFOR i: integer IN 0..5:\n"
        "\t\tUNSAFE ffi::write_integer(UNSAFE ffi::pointer_add(p, i * 8), values AT i)\n"
        "\tEND\n"
        "\tUNSAFE c_qsort(p, (5 AS u64), (8 AS u64), ANONYMOUS FUNCTION (a: pointer, b: pointer) RETURNS integer:\n"
        "\t\tVARIABLE x: integer = UNSAFE ffi::read_integer(a)\n"
        "\t\tVARIABLE y: integer = UNSAFE ffi::read_integer(b)\n"
        "\t\tIF x LESS THAN y:\n"
        "\t\t\tRETURN -1\n"
        "\t\tEND\n"
        "\t\tIF x GREATER THAN y:\n"
        "\t\t\tRETURN 1\n"
        "\t\tEND\n"
        "\t\tRETURN 0\n"
        "\tEND)\n"
        "\tFOR i: integer IN 0..5:\n"
        "\t\tprint(UNSAFE ffi::read_integer(UNSAFE ffi::pointer_add(p, i * 8)))\n"
        "\tEND\n"
        "\tUNSAFE ffi::free(p)\n"
        "END FUNCTION main\n",
        "1\n2\n5\n7\n9\n");
}

static void test_callback_error_propagates(void) {
    /* The error surfaces as the extern call's error. It runs on
       a thread so the allocation can still be freed after the
       join reports the failure as a value. */
    expect_output(
        "IMPORT std::ffi FROM std AS ffi\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION c_qsort(base: pointer, count: u64, size: u64, compare: Function(pointer, pointer) RETURNS integer) RETURNS void FROM LIBRARY \"c\" SYMBOL \"qsort\"\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE p: pointer = UNSAFE ffi::alloc(16)\n"
        "\tVARIABLE handle: JoinHandle OF void = thread_spawn(ANONYMOUS FUNCTION CAPTURE p () RETURNS void:\n"
        "\t\tUNSAFE c_qsort(p, (2 AS u64), (8 AS u64), ANONYMOUS FUNCTION (a: pointer, b: pointer) RETURNS integer:\n"
        "\t\t\tVARIABLE xs: ARRAY OF integer = ARRAY 1 END\n"
        "\t\t\tRETURN xs AT 9\n"
        "\t\tEND)\n"
        "\tEND)\n"
        "\tMATCH handle.join():\n"
        "\t\tCASE Success(v):\n"
        "\t\t\tprint(\"ok\")\n"
        "\t\tEND\n"
        "\t\tCASE Failure(e):\n"
        "\t\t\tprint(e)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tUNSAFE ffi::free(p)\n"
        "END FUNCTION main\n",
        "array index 9 is out of bounds for length 1\n");
}

static void test_variadic_extern(void) {
#if defined(_WIN32)
    /* The Windows C runtime inlines sprintf; wsprintfA is an
       exported variadic function. It has no float format, so
       the tail stays integer and string. */
    expect_output(
        "IMPORT std::ffi FROM std AS ffi\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION wsprintf(buf: pointer, fmt: string, ...) RETURNS i32 FROM LIBRARY \"user32.dll\" SYMBOL \"wsprintfA\"\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE buf: pointer = UNSAFE ffi::alloc(128)\n"
        "\tVARIABLE written: i32 = UNSAFE wsprintf(buf, \"%d %s %lld\", (42 AS i32), \"freya\", 99)\n"
        "\tprint(written)\n"
        "\tprint(UNSAFE ffi::read_byte(buf))\n"
        "\tUNSAFE ffi::free(buf)\n"
        "END FUNCTION main\n",
        "11\n52\n");
#else
    expect_output(
        "IMPORT std::ffi FROM std AS ffi\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION sprintf(buf: pointer, fmt: string, ...) RETURNS i32 FROM LIBRARY \"c\" SYMBOL \"sprintf\"\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE buf: pointer = UNSAFE ffi::alloc(128)\n"
        "\tVARIABLE written: i32 = UNSAFE sprintf(buf, \"%d %s %.2f %lld\", (42 AS i32), \"freya\", 1.5, 99)\n"
        "\tprint(written)\n"
        "\tprint(UNSAFE ffi::read_byte(buf))\n"
        "\tUNSAFE ffi::free(buf)\n"
        "END FUNCTION main\n",
        "16\n52\n");
#endif
    expect_error(
        "IMPORT std::ffi FROM std AS ffi\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION sprintf(buf: pointer, fmt: string, ...) RETURNS i32 FROM LIBRARY \"c\" SYMBOL \"sprintf\"\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE buf: pointer = UNSAFE ffi::alloc(8)\n"
        "\tprint(UNSAFE sprintf(buf, \"%d\", ARRAY 1, 2 END))\n"
        "END FUNCTION main\n",
        "no C ABI mapping");
}

static void test_representation_c_struct_by_value(void) {
    expect_output(
        "ANNOTATIONS\n"
        "\tREPRESENTATION(C)\n"
        "END\n"
        "PRIVATE STRUCTURE DivResult:\n"
        "\tPUBLIC FIELD quot: i32\n"
        "\tPUBLIC FIELD rem: i32\n"
        "END STRUCTURE DivResult\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION c_div(numer: i32, denom: i32) RETURNS DivResult FROM LIBRARY \"c\" SYMBOL \"div\"\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE d: DivResult = UNSAFE c_div((17 AS i32), (5 AS i32))\n"
        "\tprint(d.quot)\n"
        "\tprint(d.rem)\n"
        "END FUNCTION main\n",
        "3\n2\n");
#if !defined(_WIN32)
    /* ldiv_t is two longs: 16 bytes on POSIX, 8 on Windows. */
    expect_output(
        "ANNOTATIONS\n"
        "\tREPRESENTATION(C)\n"
        "END\n"
        "PRIVATE STRUCTURE LDivResult:\n"
        "\tPUBLIC FIELD quot: integer\n"
        "\tPUBLIC FIELD rem: integer\n"
        "END STRUCTURE LDivResult\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION c_ldiv(numer: integer, denom: integer) RETURNS LDivResult FROM LIBRARY \"c\" SYMBOL \"ldiv\"\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE l: LDivResult = UNSAFE c_ldiv(100, 7)\n"
        "\tprint(l.quot)\n"
        "\tprint(l.rem)\n"
        "END FUNCTION main\n",
        "14\n2\n");
    /* A double complex is a struct of two doubles by value. */
    expect_output(
        "ANNOTATIONS\n"
        "\tREPRESENTATION(C)\n"
        "END\n"
        "PRIVATE STRUCTURE Complex:\n"
        "\tPUBLIC FIELD re: float\n"
        "\tPUBLIC FIELD im: float\n"
        "END STRUCTURE Complex\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION c_carg(z: Complex) RETURNS float "
#if defined(__APPLE__)
        "FROM LIBRARY \"libm.dylib\" SYMBOL \"carg\"\n"
#else
        "FROM LIBRARY \"libm.so.6\" SYMBOL \"carg\"\n"
#endif
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE z: Complex = NEW Complex(re: 1.0, im: 0.0)\n"
        "\tprint(UNSAFE c_carg(z))\n"
        "END FUNCTION main\n",
        "0\n");
#endif
    expect_error(
        "ANNOTATIONS\n"
        "\tREPRESENTATION(C)\n"
        "END\n"
        "PRIVATE STRUCTURE Big:\n"
        "\tPUBLIC FIELD a: integer\n"
        "\tPUBLIC FIELD b: integer\n"
        "\tPUBLIC FIELD c: integer\n"
        "\tPUBLIC FIELD d: integer\n"
        "\tPUBLIC FIELD e: integer\n"
        "\tPUBLIC FIELD f: integer\n"
        "\tPUBLIC FIELD g: integer\n"
        "\tPUBLIC FIELD h: integer\n"
        "\tPUBLIC FIELD i: integer\n"
        "END STRUCTURE Big\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION f(x: Big) RETURNS integer FROM LIBRARY \"c\" SYMBOL \"f\"\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "at most 64 bytes");
    expect_error(
        "ANNOTATIONS\n"
        "\tREPRESENTATION(C)\n"
        "END\n"
        "PRIVATE STRUCTURE Named:\n"
        "\tPUBLIC FIELD name: string\n"
        "END STRUCTURE Named\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION f(x: Named) RETURNS integer FROM LIBRARY \"c\" SYMBOL \"f\"\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "no foreign layout");
}

static void test_persistent_callback_handle(void) {
    expect_output(
        "IMPORT std::ffi FROM std AS ffi\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION c_qsort(base: pointer, count: u64, size: u64, compare: Function(pointer, pointer) RETURNS integer) RETURNS void FROM LIBRARY \"c\" SYMBOL \"qsort\"\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE cmp: Callback OF Function(pointer, pointer) RETURNS integer = UNSAFE ffi::callback OF Function(pointer, pointer) RETURNS integer(ANONYMOUS FUNCTION (a: pointer, b: pointer) RETURNS integer:\n"
        "\t\tVARIABLE x: integer = UNSAFE ffi::read_integer(a)\n"
        "\t\tVARIABLE y: integer = UNSAFE ffi::read_integer(b)\n"
        "\t\tIF x LESS THAN y:\n"
        "\t\t\tRETURN -1\n"
        "\t\tEND\n"
        "\t\tIF x GREATER THAN y:\n"
        "\t\t\tRETURN 1\n"
        "\t\tEND\n"
        "\t\tRETURN 0\n"
        "\tEND)\n"
        "\tprint(cmp.is_released())\n"
        "\tprint(ffi::is_null(UNSAFE cmp.pointer()))\n"
        "\tVARIABLE p: pointer = UNSAFE ffi::alloc(24)\n"
        "\tMUTABLE VARIABLE values: ARRAY OF integer = ARRAY 3, 1, 2 END\n"
        "\tFOR i: integer IN 0..3:\n"
        "\t\tUNSAFE ffi::write_integer(UNSAFE ffi::pointer_add(p, i * 8), values AT i)\n"
        "\tEND\n"
        "\tUNSAFE c_qsort(p, (3 AS u64), (8 AS u64), cmp)\n"
        "\tFOR i: integer IN 0..3:\n"
        "\t\tprint(UNSAFE ffi::read_integer(UNSAFE ffi::pointer_add(p, i * 8)))\n"
        "\tEND\n"
        "\tprint(cmp.release())\n"
        "\tprint(cmp.release())\n"
        "\tprint(cmp.is_released())\n"
        "\tUNSAFE ffi::free(p)\n"
        "END FUNCTION main\n",
        "false\nfalse\n1\n2\n3\ntrue\nfalse\ntrue\n");
    expect_error(
        "IMPORT std::ffi FROM std AS ffi\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE cb: Callback OF Function() RETURNS void = ffi::callback OF Function() RETURNS void(ANONYMOUS FUNCTION () RETURNS void:\n"
        "\t\tprint(1)\n"
        "\tEND)\n"
        "\tprint(cb.is_released())\n"
        "END FUNCTION main\n",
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
    RUN_TEST(test_representation_c_struct_by_value);
    RUN_TEST(test_persistent_callback_handle);
    return UNITY_END();
}
