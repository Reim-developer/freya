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

/* Regression: a callback returning a string handed C a buffer
   whose last byte was copied past the Freya string instead of
   a NUL terminator, and the VM freed the temporary callback
   slot (and its string buffer) before converting the extern
   result, so a C function returning the callback's string
   read freed memory and printed garbage. The result is now
   converted before temporary slots and arguments are
   released. */

#if defined(_WIN32)
void test_regression_068_ffi_callback_string_return(void) {
    /* The helper library is built with cc -shared; the MSVC
       route is covered by the qsort callback regression. */
    TEST_PASS();
}
#else
#include <dlfcn.h>
#include <unistd.h>

void test_regression_068_ffi_callback_string_return(void) {
    char dir[] = "/tmp/freya-regression-068-XXXXXX";
    char command[1024];
    char source[2048];
    RunResult result;

    TEST_ASSERT_NOT_NULL(mkdtemp(dir));
    snprintf(command, sizeof command,
             "cat > %s/cb.c <<'C'\n"
             "double apply_cb(double (*cb)(const char*, double),"
             " const char* s, double x) { return cb(s, x); }\n"
             "const char* greet(const char* (*cb)(int), int n)"
             " { return cb(n); }\n"
             "C\n"
             "cc -shared -fPIC %s/cb.c -o %s/libcb.so",
             dir, dir, dir);
    TEST_ASSERT_EQUAL_INT(0, system(command));
    {
        /* A static binary cannot dlopen a shared library;
           the dynamic platforms cover this regression. */
        char path[512];
        void *handle;
        snprintf(path, sizeof path, "%s/libcb.so", dir);
        handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (handle == NULL) {
            TEST_PASS();
            return;
        }
        dlclose(handle);
    }

    snprintf(source, sizeof source,
             "PRIVATE UNSAFE FOREIGN FUNCTION apply_cb(IMMUTABLE VALUE cb: Function(IMMUTABLE VALUE string, IMMUTABLE VALUE float) RETURNS IMMUTABLE VALUE float, IMMUTABLE VALUE s: string, IMMUTABLE VALUE x: float) RETURNS IMMUTABLE VALUE float FROM LIBRARY \"%s/libcb.so\" SYMBOL \"apply_cb\"\n"
             "PRIVATE UNSAFE FOREIGN FUNCTION greet(IMMUTABLE VALUE cb: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE string, IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE string FROM LIBRARY \"%s/libcb.so\" SYMBOL \"greet\"\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tprint(UNSAFE apply_cb(ANONYMOUS FUNCTION (IMMUTABLE VALUE s: string, IMMUTABLE VALUE x: float) RETURNS IMMUTABLE VALUE float THEN (len(s) AS float) + x, \"hello\", 1.5))\n"
             "\tprint(UNSAFE greet(ANONYMOUS FUNCTION (IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE string THEN \"n={n}\", 42))\n"
             "END FUNCTION main\n",
             dir, dir);

    result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("6.5\nn=42\n", result.output);

}
#endif
