#include "unity.h"
#include "../test_util.h"

/* Regression: a malformed crate import crashed the parser.
   The fuzzer fed "import" followed by NUL bytes; the failed
   segment expectation returns the offending token, whose
   text is NULL, and joining segments dereferenced it
   (UBSan: null pointer passed to strlen). A malformed
   segment is a diagnostic, never a crash. */

void test_regression_083_crate_import_malformed_segment(void) {
    static const char *const sources[] = {
        "import :: as x\n",
        "import core:: as x\n",
        "import core::123 as x\n",
        "import 'core' as x\n",
        "import\n",
    };
    size_t i;
    for (i = 0; i < sizeof sources / sizeof sources[0]; i++) {
        RunResult result = run_source(sources[i]);
        TEST_ASSERT_EQUAL_INT(1, result.status);
        TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "expected"));
    }
}
