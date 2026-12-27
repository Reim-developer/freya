#include "unity.h"
#include "../test_util.h"

/* Regression: the general JIT load-retain fast path classified
   kinds by ordering, and ptr sits above the heap kinds, so
   retaining a ptr incremented the qword at the raw C address
   and corrupted FFI memory. Loading a ptr must be a plain
   scalar copy in native code, exactly as on the VM. */
void test_regression_026_jit_ptr_retain(void) {
    const char *source =
        "import std::ffi from std as ffi\n"
        "private function main() returns void:\n"
        "\tvariable p: pointer = unsafe ffi::alloc(40)\n"
        "\tfor i: integer in 0..5:\n"
        "\t\tunsafe ffi::write_integer("
        "unsafe ffi::pointer_add(p, i * 8), 100 + i)\n"
        "\tend\n"
        "\tfor i: integer in 0..5:\n"
        "\t\tprint(unsafe ffi::read_integer("
        "unsafe ffi::pointer_add(p, i * 8)))\n"
        "\tend\n"
        "\tunsafe ffi::free(p)\n"
        "end\n";
    RunResult jit = run_source_options(source, 1, 1);
    RunResult plain = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING("100\n101\n102\n103\n104\n",
                             jit.output);
    TEST_ASSERT_EQUAL_STRING(plain.output, jit.output);
}
