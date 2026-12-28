#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"
#include "../test_util.h"

/* Regression: the bodyless declarations are NATIVE FUNCTION
   (embedder-registered) and UNSAFE FOREIGN FUNCTION
   (library symbol with a mandatory UNSAFE marker, a
   mandatory library clause, and an optional symbol
   rename). The host and extern spellings are plain errors,
   a bare FOREIGN declaration without UNSAFE is a plain
   error, a missing library clause is a compile error, and
   calling an unregistered native function is a runtime
   error naming it. On the previous surface the accepted
   program did not parse, and the bare FOREIGN form was
   accepted. */

#if defined(_WIN32)
static void check_foreign_calls(void) {
    /* The helper library is built with cc -shared; the MSVC
       route is covered by the qsort callback regression. */
}
#else
#include <dlfcn.h>
#include <unistd.h>

static void check_foreign_calls(void) {
    char dir[] = "/tmp/freya-regression-164-XXXXXX";
    char command[1024];
    char source[2048];
    RunResult result;

    TEST_ASSERT_NOT_NULL(mkdtemp(dir));
    snprintf(command, sizeof command,
             "cat > %s/lib.c <<'C'\n"
             "long triple(long x) { return x * 3; }\n"
             "C\n"
             "cc -shared -fPIC %s/lib.c -o %s/libtriple.so",
             dir, dir, dir);
    TEST_ASSERT_EQUAL_INT(0, system(command));
    {
        /* A static binary cannot dlopen a shared library;
           the dynamic platforms cover the call. */
        char path[512];
        void *handle;
        snprintf(path, sizeof path, "%s/libtriple.so", dir);
        handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (handle == NULL) {
            return;
        }
        dlclose(handle);
    }

    /* The default symbol is the function name; the symbol
       clause renames it. */
    snprintf(source, sizeof source,
             "PRIVATE UNSAFE FOREIGN FUNCTION triple(x: integer) RETURNS integer FROM LIBRARY \"%s/libtriple.so\"\n"
             "PRIVATE UNSAFE FOREIGN FUNCTION times_three(x: integer) RETURNS integer FROM LIBRARY \"%s/libtriple.so\" SYMBOL \"triple\"\n"
             "PRIVATE FUNCTION main() RETURNS void:\n"
             "\tprint(UNSAFE triple(14))\n"
             "\tprint(UNSAFE times_three(14))\n"
             "END FUNCTION main\n",
             dir, dir);
    result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\n42\n", result.output);
}
#endif

void test_regression_164_native_foreign_functions(void) {
    check_foreign_calls();

    {
        RunResult result = run_source(
            "PRIVATE NATIVE FUNCTION add(x: integer, y: integer) RETURNS integer\n"
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tprint(add(20, 22))\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics,
                   "native function 'add' is not registered"),
            result.diagnostics);
    }
    {
        /* Missing library clause. */
        RunResult result = run_source(
            "PRIVATE UNSAFE FOREIGN FUNCTION labs(x: integer) RETURNS integer\n"
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tprint(UNSAFE labs(-1))\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "library clause"),
            result.diagnostics);
    }
    {
        /* UNSAFE is mandatory before FOREIGN: the bare form
           is a plain error, with no removed-spelling hint. */
        static const char *const bare[] = {
            "PRIVATE FOREIGN FUNCTION labs(x: integer) "
            "RETURNS integer FROM LIBRARY \"c\" SYMBOL "
            "\"labs\"\n",
            "PRIVATE OVERLOAD FOREIGN FUNCTION labs(x: "
            "integer) RETURNS integer FROM LIBRARY \"c\"\n",
            "PRIVATE GENERIC FOREIGN FUNCTION labs(x: "
            "integer) RETURNS integer FROM LIBRARY \"c\"\n",
            "FOREIGN FUNCTION labs(x: integer) RETURNS "
            "integer FROM LIBRARY \"c\"\n",
        };
        size_t i;
        for (i = 0; i < sizeof bare / sizeof bare[0]; i++) {
            char source[1024];
            RunResult result;
            snprintf(source, sizeof source,
                     "%sPRIVATE FUNCTION main() RETURNS "
                     "void:\n"
                     "\tprint(UNSAFE labs(-1))\n"
                     "END FUNCTION main\n",
                     bare[i]);
            result = run_source(source);
            TEST_ASSERT_EQUAL_INT_MESSAGE(
                1, result.status, result.diagnostics);
            TEST_ASSERT_NOT_NULL_MESSAGE(
                strstr(result.diagnostics,
                       "unsafe foreign function"),
                result.diagnostics);
            TEST_ASSERT_NULL_MESSAGE(
                strstr(result.diagnostics, "was removed"),
                result.diagnostics);
        }
    }
    {
        RunResult result = run_source(
            "PRIVATE host FUNCTION add(x: integer, y: integer) RETURNS integer\n"
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tprint(add(1, 2))\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
    }
    {
        RunResult result = run_source(
            "PRIVATE UNSAFE extern FUNCTION labs(x: integer) RETURNS integer from \"c\" SYMBOL \"labs\"\n"
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tprint(UNSAFE labs(-1))\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
    }
}
