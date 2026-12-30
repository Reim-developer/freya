#include "../test_util.h"
#include "unity.h"

/* Regression: a missing std module produced a kilobyte
   one-line diagnostic listing every searched root, leaking
   the Bazel cache hash, with help telling the user to
   check build.frey even when the install itself was
   broken; a typo'd module got no did-you-mean; and
   freya doctor never probed its own standard library, so
   a std-less install reported toolchains ready.
   The typo case is exercised here against the real std
   tree; the broken-install case (no std tree anywhere
   searched) is covered by regression 095's manifest
   layout branch and by the isolated-binary probe, since
   an in-process test cannot hide the checkout's std tree
   from the executable-ancestor search. */
void test_regression_131_std_discovery_diagnostics(void) {
    RunResult result = run_source(
        "FROM std IMPORT fss\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    const char *newline;
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "error[E0901]: module 'std::fss' not found in the "
        "standard library"));
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "no such module in std"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "= help: did you mean "
                                "'std::fs'?"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "= note: standard library root:"));
    /* No searched-root dump and no build-cache hash: the
       headline is short and any _bazel_root component is
       masked. */
    TEST_ASSERT_NULL(strstr(result.diagnostics, "searched for"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "build.frey"));
    newline = strchr(result.diagnostics, '\n');
    TEST_ASSERT_NOT_NULL(newline);
    TEST_ASSERT_TRUE(newline - result.diagnostics < 160);
    if (strstr(result.diagnostics, "_bazel_root/") != NULL) {
        TEST_ASSERT_NOT_NULL(
            strstr(result.diagnostics, "_bazel_root/<...>"));
    }

    result = run_source(
        "FROM std IMPORT string\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "did you mean "
                                "'std::strings'?"));

    /* Doctor's probe: the sentinel module resolves through
       the same search imports use, and the reported root
       is display text with any cache hash masked. */
    {
        char root[4096];
        size_t searched = 0;
        TEST_ASSERT_TRUE(freya_std_library_probe(
            root, sizeof root, &searched));
        TEST_ASSERT_TRUE(root[0] != '\0');
        TEST_ASSERT_TRUE(searched > 0);
        if (strstr(root, "_bazel_root/") != NULL) {
            TEST_ASSERT_NOT_NULL(
                strstr(root, "_bazel_root/<...>"));
        }
    }
}
