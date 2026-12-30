#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <direct.h>
#else
#include <unistd.h>
#endif

#include "unity.h"
#include "../test_util.h"

/* Regression: fs::glob matching allocated nine heap buffers
   per filename (audit 2026-12-25, ~1.5 us per name). Names
   up to 64 bytes now match through stack buffers sized from
   the decode cap; longer names keep the heap path. Both
   paths must give identical results, including star,
   question, literal, empty, and hostile patterns, and a
   name past the stack bound. */
void test_regression_136_glob_stack_buffers(void) {
    const char *dir = "freya-regression-136-glob";
    const char *names[] = {"alpha.txt", "beta.txt", "gamma.log",
                           "a.txt"};
    char long_name[96];
    char path[256];
    size_t i;
    int made;
    RunResult result;
#if defined(_WIN32)
    made = _mkdir(dir) == 0;
#else
    made = mkdir(dir, 0777) == 0;
#endif
    TEST_ASSERT_TRUE(made);
    for (i = 0; i < sizeof names / sizeof names[0]; i++) {
        FILE *file;
        snprintf(path, sizeof path, "%s/%s", dir, names[i]);
        file = fopen(path, "wb");
        TEST_ASSERT_NOT_NULL(file);
        fclose(file);
    }
    memset(long_name, 'x', 80);
    memcpy(long_name + 80, ".txt", 5);
    snprintf(path, sizeof path, "%s/%s", dir, long_name);
    {
        FILE *file = fopen(path, "wb");
        TEST_ASSERT_NOT_NULL(file);
        fclose(file);
    }
    result = run_source_options(
        "FROM std IMPORT fs\n"
        "PRIVATE FUNCTION show(IMMUTABLE VALUE pattern: string) RETURNS IMMUTABLE VALUE void:\n"
        "\tMATCH fs::glob(\"freya-regression-136-glob\", pattern):\n"
        "\t\tCASE Success(IMMUTABLE VALUE names):\n"
        "\t\t\tprint(len(names))\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION show\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tshow(\"*.txt\")\n"
        "\tshow(\"*.log\")\n"
        "\tshow(\"?????.txt\")\n"
        "\tshow(\"alpha.txt\")\n"
        "\tshow(\"ALPHA.txt\")\n"
        "\tshow(EMPTY STRING)\n"
        "\tshow(\"*\")\n"
        "\tshow(\"*a*a*a*a*a*a*a*a*a*a*b\")\n"
        "\tshow(\"x*.txt\")\n"
        "END FUNCTION main\n",
        0, 1);
    for (i = 0; i < sizeof names / sizeof names[0]; i++) {
        snprintf(path, sizeof path, "%s/%s", dir, names[i]);
        remove(path);
    }
    snprintf(path, sizeof path, "%s/%s", dir, long_name);
    remove(path);
#if defined(_WIN32)
    _rmdir(dir);
#else
    rmdir(dir);
#endif
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    /* *.txt: alpha, beta, a, and the 84-byte name.
       ?????.txt: alpha only (beta has 4, a has 1, the long
       name has 80, gamma is .log). x*.txt: the long name. */
    TEST_ASSERT_EQUAL_STRING("4\n1\n1\n1\n0\n0\n5\n0\n1\n",
                             result.output);
}
