#include "unity.h"
#include "../test_util.h"

/* Regression: the general JIT load-retain fast path classified
   kinds by ordering, and ptr sits above the heap kinds, so
   retaining a ptr incremented the qword at the raw C address
   and corrupted FFI memory. Loading a ptr must be a plain
   scalar copy in native code, exactly as on the VM. */
void test_regression_026_jit_ptr_retain(void) {
    const char *source =
        "FROM std IMPORT ffi\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE p: pointer = UNSAFE ffi::alloc(40)\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..5:\n"
        "\t\tUNSAFE ffi::write_integer(UNSAFE ffi::pointer_add(p, i * 8), 100 + i)\n"
        "\tEND\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..5:\n"
        "\t\tprint(UNSAFE ffi::read_integer(UNSAFE ffi::pointer_add(p, i * 8)))\n"
        "\tEND\n"
        "\tUNSAFE ffi::free(p)\n"
        "END FUNCTION main\n";
    RunResult jit = run_source_options(source, 1, 1);
    RunResult plain = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING("100\n101\n102\n103\n104\n",
                             jit.output);
    TEST_ASSERT_EQUAL_STRING(plain.output, jit.output);
}
