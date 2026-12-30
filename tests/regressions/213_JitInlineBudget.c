#include <string.h>

#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: the leaf-inline callee budget was 96 bytecode
   bytes, and a two-variant enumeration match compiles to
   103 bytes, so the canonical small dispatch function took
   the general call helper on every trip while the same
   match written inline in the caller ran several times
   faster. The callee budget is now 192 bytes; the total
   spliced-byte budget per caller is unchanged, so caller
   growth stays bounded exactly as before. The
   native-entry bound below fails at the old budget: an
   inlined call enters no native frame. */

void test_regression_213_jit_inline_budget(void) {
    const char *source =
        "PRIVATE ENUMERATION Shape:\n"
        "\tCircle(integer)\n"
        "\tSquare(integer)\n"
        "END ENUMERATION Shape\n"
        "PRIVATE FUNCTION area(IMMUTABLE VALUE shape: Shape) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN MATCH shape { CASE Circle(IMMUTABLE VALUE r) THEN r * r, "
        "CASE Square(IMMUTABLE VALUE s) THEN s * s }\n"
        "END FUNCTION area\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE shape: Shape = Shape::Circle(7)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + area(shape) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n";
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING("980000\n", jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
#if FREYA_JIT_SUPPORTED
    {
        char message[160];
        snprintf(message, sizeof message,
                 "hot enumeration dispatch entered native "
                 "frames per trip: %zu entries over 20000 "
                 "trips",
                 jit.stats.jit_calls);
        TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_calls < 100,
                                 message);
    }
#endif
}
