#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"
#include "cpp_program.h"

/* Regression: generated C++ could not call an extern function
   with a callback parameter at all. The callback bridge was
   demanded only by Callback<F> types and ffi::callback, never
   by an extern fn parameter, so a closure argument named
   CallbackBridge_-1; ffi::callback emitted callback_N::make
   for a bridge named CallbackBridge_N; the Callback runtime
   had no release(); a persistent handle could not fill the
   wrapper's Function parameter; and ptr arguments were cast
   with the invalid functional cast void*(value). The checker
   also var Callback<F> fill any fn type, so assigning a
   handle to a function variable and calling it segfaulted
   the VM after release. A handle now fills only an extern
   callback parameter directly, and both backends run closure
   and persistent qsort comparators identically. */

static const char *program_source =
    "import std::ffi from std as ffi\n"
    "private unsafe extern function c_qsort(base: ptr, count: u64, "
    "size: u64, compare: Function(ptr, ptr) -> int) -> void from "
    "\"c\" symbol \"qsort\"\n"
    "private function main() -> void:\n"
    "\tvar p: ptr = unsafe ffi::alloc(24)\n"
    "\tmutable var values: int[] = [3, 1, 2]\n"
    "\tfor i: int in 0..3:\n"
    "\t\tunsafe ffi::write_int(unsafe ffi::ptr_add(p, i * 8), "
    "values[i])\n"
    "\tend\n"
    "\tunsafe c_qsort(p, u64(3), u64(8), "
    "anonymous function (a: ptr, b: ptr) -> int:\n"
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
    "\tfor i: int in 0..3:\n"
    "\t\tprint(unsafe ffi::read_int(unsafe ffi::ptr_add(p, "
    "i * 8)))\n"
    "\tend\n"
    "\tvar cmp: Callback<Function(ptr, ptr) -> int> = unsafe "
    "ffi::callback<Function(ptr, ptr) -> int>("
    "anonymous function (a: ptr, b: ptr) -> int:\n"
    "\t\tvar x: int = unsafe ffi::read_int(a)\n"
    "\t\tvar y: int = unsafe ffi::read_int(b)\n"
    "\t\tif x > y:\n"
    "\t\t\treturn -1\n"
    "\t\tend\n"
    "\t\tif x < y:\n"
    "\t\t\treturn 1\n"
    "\t\tend\n"
    "\t\treturn 0\n"
    "\tend)\n"
    "\tunsafe c_qsort(p, u64(3), u64(8), cmp)\n"
    "\tfor i: int in 0..3:\n"
    "\t\tprint(unsafe ffi::read_int(unsafe ffi::ptr_add(p, "
    "i * 8)))\n"
    "\tend\n"
    "\tprint(cmp.release())\n"
    "\tprint(cmp.release())\n"
    "\tprint(cmp.is_released())\n"
    "\tprint(unsafe ffi::is_null(unsafe cmp.ptr()))\n"
    "\tunsafe ffi::free(p)\n"
    "end\n";

static const char *expected_output =
    "1\n2\n3\n3\n2\n1\ntrue\nfalse\ntrue\ntrue\n";

void test_regression_066_cpp_ffi_callbacks(void) {
    RunResult result = run_source(program_source);
    char *generated;
    char *out = NULL;
    char *err = NULL;
    int status;

    if (result.status != 0 &&
        (strstr(result.diagnostics,
                "FFI: cannot load library 'c'") != NULL ||
         strstr(result.diagnostics,
                "has no symbol 'qsort'") != NULL)) {
        /* A static binary without process-symbol lookup
           cannot run the VM half; the generated half and the
           checker half below still cover the regression. */
    } else {
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_EQUAL_STRING(expected_output, result.output);
    }

    generated = cpp_regression_generate(program_source);
    status = cpp_regression_build_run("066", generated, NULL,
                                      &out, &err);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, status, err);
    TEST_ASSERT_EQUAL_STRING(expected_output, out);
    TEST_ASSERT_EQUAL_STRING("", err);
    free(generated);
    free(out);
    free(err);

    /* A handle is not a function value: the checker rejects
       the assignment instead of the VM calling a released
       slot through a function variable. */
    result = run_source(
        "import std::ffi from std as ffi\n"
        "private function apply(f: Function(int) -> int, x: int) -> int:\n"
        "\treturn f(x)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar cb: Callback<Function(int) -> int> = unsafe "
        "ffi::callback<Function(int) -> int>(anonymous function (x: int) -> int => "
        "x + 1)\n"
        "\tvar f: Function(int) -> int = cb\n"
        "\tprint(apply(cb, 1))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "a Callback handle is not a Freya function value"));
}
