#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif

#include <stdint.h>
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
   error naming it. LIBRARY "c" and "m" resolve the
   documented static registry (labs, strlen, sqrt, div,
   sprintf-class) with no dynamic loader at all, so the
   static tier-2 binaries run the same check; a symbol
   outside the registry is a plain error naming the static
   limit. On the previous surface the accepted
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
             "PRIVATE UNSAFE FOREIGN FUNCTION triple(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"%s/libtriple.so\"\n"
             "PRIVATE UNSAFE FOREIGN FUNCTION times_three(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"%s/libtriple.so\" SYMBOL \"triple\"\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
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


/* LIBRARY "c" / "m" through the static registry: no
   dlopen gate, so static musl and glibc tier-2 binaries
   exercise exactly this path. */
static void check_c_library_registry(void) {
    /* Declared widths match the platform C library: long
       and size_t are 32-bit on the armv7 tier. Structure
       and variadic foreign calls are a plain error on
       32-bit platforms, so div and sprintf run only where
       the dispatch supports them. */
#if UINTPTR_MAX < UINT64_MAX
#define REGISTRY_LONG "i32"
#define REGISTRY_SIZE "u32"
#define REGISTRY_CAST " AS i32"
#else
#define REGISTRY_LONG "integer"
#define REGISTRY_SIZE "u64"
#define REGISTRY_CAST ""
#endif
    RunResult result = run_source(
        "FROM std IMPORT ffi\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION labs(IMMUTABLE VALUE x: " REGISTRY_LONG
        ") RETURNS IMMUTABLE VALUE " REGISTRY_LONG " FROM LIBRARY \"c\" "
        "SYMBOL \"labs\"\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION c_strlen(IMMUTABLE VALUE s: string) "
        "RETURNS IMMUTABLE VALUE " REGISTRY_SIZE " FROM LIBRARY \"c\" "
        "SYMBOL \"strlen\"\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION c_sqrt(IMMUTABLE VALUE x: float) "
        "RETURNS IMMUTABLE VALUE float FROM LIBRARY \"m\" SYMBOL \"sqrt\"\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(UNSAFE labs(-42" REGISTRY_CAST "))\n"
        "\tprint(UNSAFE c_strlen(\"hello\"))\n"
        "\tprint(UNSAFE c_sqrt(16.0))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\n5\n4\n", result.output);
#if UINTPTR_MAX >= UINT64_MAX
    result = run_source(
        "ANNOTATIONS\n"
        "\tREPRESENTATION(C)\n"
        "END\n"
        "PRIVATE STRUCTURE DivResult:\n"
        "\tPUBLIC MUTABLE VALUE FIELD quot: i32\n"
        "\tPUBLIC MUTABLE VALUE FIELD rem: i32\n"
        "END STRUCTURE DivResult\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION c_div(IMMUTABLE VALUE numer: i32, "
        "IMMUTABLE VALUE denom: i32) RETURNS IMMUTABLE VALUE DivResult FROM LIBRARY \"c\" "
        "SYMBOL \"div\"\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE d: DivResult = UNSAFE c_div(17 AS i32, "
        "5 AS i32)\n"
        "\tprint(d.quot)\n"
        "\tprint(d.rem)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("3\n2\n", result.output);
#endif
#if !defined(_WIN32) && UINTPTR_MAX >= UINT64_MAX
    result = run_source(
        "FROM std IMPORT ffi\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION c_sprintf(IMMUTABLE VALUE buf: pointer, IMMUTABLE VALUE fmt: string, ...) RETURNS IMMUTABLE VALUE i32 FROM LIBRARY \"c\" SYMBOL \"sprintf\"\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE buf: pointer = UNSAFE ffi::alloc(64)\n"
        "\tprint(UNSAFE c_sprintf(buf, \"%d-%s\", 42 AS i32, \"freya\"))\n"
        "\tUNSAFE ffi::free(buf)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("8\n", result.output);
#endif
    /* Outside the registry: a plain error naming the static
       limit, never a crash or a silent zero. */
    result = run_source(
        "PRIVATE UNSAFE FOREIGN FUNCTION missing(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"c\" SYMBOL \"freya_no_such_c_symbol_xyz\"\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(UNSAFE missing(1))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "documented C library "
                                   "registry"),
        result.diagnostics);
}

void test_regression_164_native_foreign_functions(void) {
    check_foreign_calls();
    check_c_library_registry();

    {
        RunResult result = run_source(
            "PRIVATE NATIVE FUNCTION add(IMMUTABLE VALUE x: integer, IMMUTABLE VALUE y: integer) RETURNS IMMUTABLE VALUE integer\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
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
            "PRIVATE UNSAFE FOREIGN FUNCTION labs(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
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
            "PRIVATE FOREIGN FUNCTION labs(IMMUTABLE VALUE x: integer) "
            "RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"c\" SYMBOL "
            "\"labs\"\n",
            "PRIVATE OVERLOAD FOREIGN FUNCTION labs(IMMUTABLE VALUE x: "
            "integer) RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"c\"\n",
            "PRIVATE GENERIC FOREIGN FUNCTION labs(IMMUTABLE VALUE x: "
            "integer) RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"c\"\n",
            "FOREIGN FUNCTION labs(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE "
            "integer FROM LIBRARY \"c\"\n",
        };
        size_t i;
        for (i = 0; i < sizeof bare / sizeof bare[0]; i++) {
            char source[1024];
            RunResult result;
            snprintf(source, sizeof source,
                     "%sPRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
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
            "PRIVATE host FUNCTION add(IMMUTABLE VALUE x: integer, IMMUTABLE VALUE y: integer) RETURNS IMMUTABLE VALUE integer\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(add(1, 2))\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
    }
    {
        RunResult result = run_source(
            "PRIVATE UNSAFE extern FUNCTION labs(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer from \"c\" SYMBOL \"labs\"\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(UNSAFE labs(-1))\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
    }
}
