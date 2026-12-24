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
#include "cpp_program.h"

/* Regression: a callback returning a string handed C a buffer
   whose last byte was copied past the Freya string instead of
   a NUL terminator, and the VM freed the temporary callback
   slot (and its string buffer) before converting the extern
   result, so a C function returning the callback's string
   read freed memory and printed garbage. Generated C++ was
   correct. The result is now converted before temporary
   slots and arguments are released, in both backends. */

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
    char *generated;
    char *out = NULL;
    char *err = NULL;
    int status;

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
             "private unsafe extern function apply_cb("
             "cb: Function(string, float) -> float, s: string, "
             "x: float) -> float from \"%s/libcb.so\" "
             "symbol \"apply_cb\"\n"
             "private unsafe extern function greet("
             "cb: Function(int) -> string, n: int) -> string "
             "from \"%s/libcb.so\" symbol \"greet\"\n"
             "private function main() -> void:\n"
             "\tprint(unsafe apply_cb("
             "anonymous function (s: string, x: float) -> float => "
             "float(len(s)) + x, \"hello\", 1.5))\n"
             "\tprint(unsafe greet("
             "anonymous function (n: int) -> string => \"n={n}\", 42))\n"
             "end\n",
             dir, dir);

    result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("6.5\nn=42\n", result.output);

    generated = cpp_regression_generate(source);
    status = cpp_regression_build_run("068", generated, NULL,
                                      &out, &err);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, status, err);
    TEST_ASSERT_EQUAL_STRING("6.5\nn=42\n", out);
    TEST_ASSERT_EQUAL_STRING("", err);
    free(generated);
    free(out);
    free(err);
}
#endif
