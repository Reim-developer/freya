#include "unity.h"
#include "../test_util.h"

/* Regression: crypto::random_bytes fell back to the seeded PRNG
   when /dev/urandom was unavailable, and that fallback loop
   incremented the wrong variable, writing one byte forever
   (or past the buffer). Bytes now come from the mbedTLS
   entropy source and failure is a runtime error. Two draws
   of 32 bytes must be full-length hex and must differ. */
void test_regression_031_random_bytes_hex(void) {
    RunResult result = run_source(
        "FROM std IMPORT crypto\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE a: string = crypto::random_bytes(32)\n"
        "\tIMMUTABLE VALUE VARIABLE b: string = crypto::random_bytes(32)\n"
        "\tprint(len(a))\n"
        "\tprint(len(b))\n"
        "\tprint(a NOT EQUAL b)\n"
        "\tprint(len(crypto::random_bytes(0)))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("64\n64\ntrue\n0\n", result.output);
}
