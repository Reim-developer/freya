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

/* Regression: REPRESENTATION(C), REPRESENTATION(PACKED), and
   REPRESENTATION(TRANSPARENT) declare the layout of a
   structure, and every structure crossing a FOREIGN
   boundary, directly or nested inside another represented
   structure, must declare one. The foreign calls below run
   against a real shared library compiled from
   tests/ffi_helper/representation_helper.c by the platform
   C compiler, so the offsets and padding observed are the C
   compiler's: boolean/integer/boolean is 24 bytes with the
   integer at offset 8 under C and 10 bytes with the integer
   at offset 1 under PACKED, a TRANSPARENT wrapper travels
   exactly as its one field, nested represented structures
   keep their own layout inside the outer one, and a generic
   wrapper is validated at its concrete instantiation.
   Removing the annotation requirement lets the missing
   layout programs compile and fails this test; marshaling
   PACKED with C padding (or the reverse) changes the sums
   the C helper computes and fails it too. The same program
   runs on the VM and under forced JIT. */

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#if UINTPTR_MAX >= UINT64_MAX
static const char *const HELPER_NAMES[] = {
    "libfreya_representation_helper.so",
    "libfreya_representation_helper.dylib",
    "freya_representation_helper.dll",
    "libfreya_representation_helper.dll",
};

static int helper_loadable(const char *path) {
#if defined(_WIN32)
    HMODULE handle = LoadLibraryA(path);
    if (handle == NULL) {
        return 0;
    }
    if (GetProcAddress(handle, "freya_repr_c24_offsets") ==
        NULL) {
        FreeLibrary(handle);
        return 0;
    }
    FreeLibrary(handle);
    return 1;
#else
    void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (handle == NULL) {
        return 0;
    }
    if (dlsym(handle, "freya_repr_c24_offsets") == NULL) {
        dlclose(handle);
        return 0;
    }
    dlclose(handle);
    return 1;
#endif
}

static int file_exists(const char *path) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return 0;
    }
    fclose(file);
    return 1;
}

/* Bazel runfiles: POSIX materializes the helper under
   TEST_SRCDIR/_main; Windows runfiles are manifest-only, so
   the manifest beside TEST_SRCDIR maps the logical path to
   the real DLL. */
static int resolve_helper(char *out, size_t size) {
    const char *srcdir = getenv("TEST_SRCDIR");
    const char *manifest = getenv("RUNFILES_MANIFEST_FILE");
    size_t i;
    for (i = 0; i < sizeof HELPER_NAMES / sizeof HELPER_NAMES[0];
         i++) {
        char candidate[2048];
        /* A bare file name would make dlopen search the
           library path instead of the working directory, so
           every candidate carries a directory. */
        snprintf(candidate, sizeof candidate, "./%s",
                 HELPER_NAMES[i]);
        if (srcdir == NULL && file_exists(candidate)) {
            snprintf(out, size, "%s", candidate);
            return 1;
        }
        if (srcdir != NULL) {
            snprintf(candidate, sizeof candidate, "%s/_main/%s",
                     srcdir, HELPER_NAMES[i]);
            if (file_exists(candidate)) {
                snprintf(out, size, "%s", candidate);
                return 1;
            }
            snprintf(candidate, sizeof candidate, "%s/%s", srcdir,
                     HELPER_NAMES[i]);
            if (file_exists(candidate)) {
                snprintf(out, size, "%s", candidate);
                return 1;
            }
        }
    }
    {
        char manifest_path[2048];
        const char *paths[2];
        size_t p;
        paths[0] = manifest;
        manifest_path[0] = '\0';
        if (srcdir != NULL) {
            snprintf(manifest_path, sizeof manifest_path,
                     "%s_manifest", srcdir);
        }
        paths[1] = manifest_path[0] != '\0' ? manifest_path : NULL;
        for (p = 0; p < 2; p++) {
            FILE *file;
            char line[4096];
            if (paths[p] == NULL) {
                continue;
            }
            file = fopen(paths[p], "rb");
            if (file == NULL) {
                continue;
            }
            while (fgets(line, sizeof line, file) != NULL) {
                for (i = 0;
                     i < sizeof HELPER_NAMES /
                             sizeof HELPER_NAMES[0];
                     i++) {
                    char key[512];
                    size_t key_length;
                    snprintf(key, sizeof key, "_main/%s ",
                             HELPER_NAMES[i]);
                    key_length = strlen(key);
                    if (strncmp(line, key, key_length) == 0) {
                        char *real = line + key_length;
                        size_t length = strlen(real);
                        while (length > 0 &&
                               (real[length - 1] == '\n' ||
                                real[length - 1] == '\r')) {
                            real[--length] = '\0';
                        }
                        if (file_exists(real)) {
                            snprintf(out, size, "%s", real);
                            fclose(file);
                            return 1;
                        }
                    }
                }
            }
            fclose(file);
        }
    }
    return 0;
}

static void append_text(char *dst, size_t size,
                        const char *text) {
    size_t used = strlen(dst);
    size_t length = strlen(text);
    TEST_ASSERT_TRUE(used + length < size);
    memcpy(dst + used, text, length + 1);
}

static void append_decl(char *dst, size_t size,
                        const char *library, const char *prefix,
                        const char *symbol) {
    append_text(dst, size, prefix);
    append_text(dst, size, library);
    append_text(dst, size, "\" SYMBOL \"");
    append_text(dst, size, symbol);
    append_text(dst, size, "\"\n");
}

static void check_foreign_calls(const char *library) {
    static char source[16384];
    static char escaped[2048];
    size_t at = 0;
    size_t i;
    RunResult vm;
    RunResult jit;
    for (i = 0; library[i] != '\0' && at + 2 < sizeof escaped;
         i++) {
        if (library[i] == '\\' || library[i] == '"') {
            escaped[at++] = '\\';
        }
        escaped[at++] = library[i];
    }
    escaped[at] = '\0';
    source[0] = '\0';
    append_text(source, sizeof source,
                "FROM std IMPORT typing\n"
                "ANNOTATIONS\n"
                "\tREPRESENTATION(C)\n"
                "END\n"
                "PRIVATE STRUCTURE C24:\n"
                "\tPUBLIC MUTABLE VALUE FIELD a: boolean\n"
                "\tPUBLIC MUTABLE VALUE FIELD b: integer\n"
                "\tPUBLIC MUTABLE VALUE FIELD c: boolean\n"
                "END STRUCTURE C24\n"
                "ANNOTATIONS\n"
                "\tREPRESENTATION(PACKED)\n"
                "END\n"
                "PRIVATE STRUCTURE P10:\n"
                "\tPUBLIC MUTABLE VALUE FIELD a: boolean\n"
                "\tPUBLIC MUTABLE VALUE FIELD b: integer\n"
                "\tPUBLIC MUTABLE VALUE FIELD c: boolean\n"
                "END STRUCTURE P10\n"
                "ANNOTATIONS\n"
                "\tREPRESENTATION(TRANSPARENT)\n"
                "END\n"
                "PRIVATE STRUCTURE Meters:\n"
                "\tPUBLIC MUTABLE VALUE FIELD value: float\n"
                "END STRUCTURE Meters\n"
                "ANNOTATIONS\n"
                "\tREPRESENTATION(TRANSPARENT)\n"
                "END\n"
                "PRIVATE STRUCTURE Ratio:\n"
                "\tPUBLIC MUTABLE VALUE FIELD value: f32\n"
                "END STRUCTURE Ratio\n"
                "ANNOTATIONS\n"
                "\tREPRESENTATION(TRANSPARENT)\n"
                "END\n"
                "PRIVATE STRUCTURE Count:\n"
                "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
                "END STRUCTURE Count\n"
                "ANNOTATIONS\n"
                "\tREPRESENTATION(C)\n"
                "END\n"
                "PRIVATE STRUCTURE Inner:\n"
                "\tPUBLIC MUTABLE VALUE FIELD x: i32\n"
                "\tPUBLIC MUTABLE VALUE FIELD y: i32\n"
                "END STRUCTURE Inner\n"
                "ANNOTATIONS\n"
                "\tREPRESENTATION(TRANSPARENT)\n"
                "END\n"
                "PRIVATE STRUCTURE InnerBox:\n"
                "\tPUBLIC MUTABLE VALUE FIELD inner: Inner\n"
                "END STRUCTURE InnerBox\n"
                "ANNOTATIONS\n"
                "\tREPRESENTATION(C)\n"
                "END\n"
                "PRIVATE STRUCTURE Outer:\n"
                "\tPUBLIC MUTABLE VALUE FIELD tag: boolean\n"
                "\tPUBLIC MUTABLE VALUE FIELD inner: Inner\n"
                "\tPUBLIC MUTABLE VALUE FIELD tail: integer\n"
                "END STRUCTURE Outer\n"
                "ANNOTATIONS\n"
                "\tREPRESENTATION(PACKED)\n"
                "END\n"
                "PRIVATE STRUCTURE PackedOuter:\n"
                "\tPUBLIC MUTABLE VALUE FIELD tag: boolean\n"
                "\tPUBLIC MUTABLE VALUE FIELD inner: Inner\n"
                "\tPUBLIC MUTABLE VALUE FIELD tail: boolean\n"
                "END STRUCTURE PackedOuter\n"
                "ANNOTATIONS\n"
                "\tREPRESENTATION(C)\n"
                "END\n"
                "PRIVATE STRUCTURE OuterPackedInner:\n"
                "\tPUBLIC MUTABLE VALUE FIELD tag: boolean\n"
                "\tPUBLIC MUTABLE VALUE FIELD inner: P10\n"
                "\tPUBLIC MUTABLE VALUE FIELD tail: integer\n"
                "END STRUCTURE OuterPackedInner\n"
                "ANNOTATIONS\n"
                "\tREPRESENTATION(PACKED)\n"
                "END\n"
                "PRIVATE STRUCTURE PackedFloat:\n"
                "\tPUBLIC MUTABLE VALUE FIELD tag: boolean\n"
                "\tPUBLIC MUTABLE VALUE FIELD value: f32\n"
                "END STRUCTURE PackedFloat\n"
                "ANNOTATIONS\n"
                "\tREPRESENTATION(C)\n"
                "END\n"
                "PRIVATE STRUCTURE FloatPair:\n"
                "\tPUBLIC MUTABLE VALUE FIELD a: f32\n"
                "\tPUBLIC MUTABLE VALUE FIELD b: f32\n"
                "END STRUCTURE FloatPair\n"
                "ANNOTATIONS\n"
                "\tREPRESENTATION(TRANSPARENT)\n"
                "END\n"
                "PRIVATE GENERIC STRUCTURE Wrapper WHERE T: typing::AnyType:\n"
                "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
                "END STRUCTURE Wrapper\n");
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION c24_offsets() RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"",
                "freya_repr_c24_offsets");
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION c24_sum(IMMUTABLE VALUE v: C24) RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"",
                "freya_repr_c24_sum");
#if !defined(_WIN32) || !defined(_M_ARM64)
    /* A returned structure over 16 bytes is
       checker-rejected on Windows ARM64. */
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION c24_make(IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE C24 FROM LIBRARY \"",
                "freya_repr_c24_make");
#endif
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION p10_offsets() RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"",
                "freya_repr_p10_offsets");
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION p10_sum(IMMUTABLE VALUE v: P10) RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"",
                "freya_repr_p10_sum");
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION p10_make(IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE P10 FROM LIBRARY \"",
                "freya_repr_p10_make");
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION td(IMMUTABLE VALUE v: Meters) RETURNS IMMUTABLE VALUE Meters FROM LIBRARY \"",
                "freya_repr_transparent_double");
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION tf(IMMUTABLE VALUE v: Ratio) RETURNS IMMUTABLE VALUE Ratio FROM LIBRARY \"",
                "freya_repr_transparent_float");
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION ti(IMMUTABLE VALUE v: Count) RETURNS IMMUTABLE VALUE Count FROM LIBRARY \"",
                "freya_repr_transparent_int");
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION inner_sum(IMMUTABLE VALUE v: InnerBox) RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"",
                "freya_repr_inner_sum");
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION outer_sum(IMMUTABLE VALUE v: Outer) RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"",
                "freya_repr_outer_sum");
#if !defined(_WIN32) || !defined(_M_ARM64)
    /* A returned structure over 16 bytes is
       checker-rejected on Windows ARM64. */
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION outer_make(IMMUTABLE VALUE t: integer) RETURNS IMMUTABLE VALUE Outer FROM LIBRARY \"",
                "freya_repr_outer_make");
#endif
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION packed_outer_sum(IMMUTABLE VALUE v: PackedOuter) RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"",
                "freya_repr_packed_outer_sum");
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION outer_packed_inner_sum(IMMUTABLE VALUE v: OuterPackedInner) RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"",
                "freya_repr_outer_packed_inner_sum");
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION packed_float_sum(IMMUTABLE VALUE v: PackedFloat) RETURNS IMMUTABLE VALUE float FROM LIBRARY \"",
                "freya_repr_packed_float_sum");
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION packed_float_make(IMMUTABLE VALUE x: f32) RETURNS IMMUTABLE VALUE PackedFloat FROM LIBRARY \"",
                "freya_repr_packed_float_make");
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION float_pair_sum(IMMUTABLE VALUE v: FloatPair) RETURNS IMMUTABLE VALUE float FROM LIBRARY \"",
                "freya_repr_float_pair_sum");
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION float_pair_make(IMMUTABLE VALUE x: f32) RETURNS IMMUTABLE VALUE FloatPair FROM LIBRARY \"",
                "freya_repr_float_pair_make");
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION wrapper_int(IMMUTABLE VALUE v: Wrapper OF integer) RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"",
                "freya_repr_wrapper_int");
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION wrapper_double(IMMUTABLE VALUE v: Wrapper OF float) RETURNS IMMUTABLE VALUE float FROM LIBRARY \"",
                "freya_repr_wrapper_double");
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION spill_packed(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer, IMMUTABLE VALUE c: integer, IMMUTABLE VALUE d: integer, IMMUTABLE VALUE e: integer, IMMUTABLE VALUE f: integer, IMMUTABLE VALUE g: integer, IMMUTABLE VALUE h: integer, IMMUTABLE VALUE v: P10, IMMUTABLE VALUE flag: boolean, IMMUTABLE VALUE tail: integer) RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"",
                "freya_repr_spill_packed");
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION spill_float_pair(IMMUTABLE VALUE a: float, IMMUTABLE VALUE b: float, IMMUTABLE VALUE c: float, IMMUTABLE VALUE d: float, IMMUTABLE VALUE e: float, IMMUTABLE VALUE f: float, IMMUTABLE VALUE v: FloatPair) RETURNS IMMUTABLE VALUE float FROM LIBRARY \"",
                "freya_repr_spill_float_pair");
    append_decl(source, sizeof source, escaped,
                "PRIVATE UNSAFE FOREIGN FUNCTION variadic_packed(IMMUTABLE VALUE v: P10, ...) RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"",
                "freya_repr_variadic_packed");
    append_text(source, sizeof source,
                "PRIVATE FUNCTION work() RETURNS IMMUTABLE VALUE integer:\n"
                "\tRETURN UNSAFE p10_sum(NEW P10(a: TRUE, b: 1, c: TRUE)) + UNSAFE c24_sum(NEW C24(a: TRUE, b: 2, c: FALSE))\n"
                "END FUNCTION work\n"
                "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                "\tprint(UNSAFE c24_offsets())\n"
                "\tprint(UNSAFE c24_sum(NEW C24(a: TRUE, b: 42, c: TRUE)))\n");
#if !defined(_WIN32) || !defined(_M_ARM64)
    append_text(source, sizeof source,
                "\tIMMUTABLE VALUE VARIABLE c: C24 = UNSAFE c24_make(7)\n"
                "\tprint(c.a)\n"
                "\tprint(c.b)\n"
                "\tprint(c.c)\n");
#endif
    append_text(source, sizeof source,
                "\tprint(UNSAFE p10_offsets())\n"
                "\tprint(UNSAFE p10_sum(NEW P10(a: TRUE, b: 42, c: TRUE)))\n"
                "\tIMMUTABLE VALUE VARIABLE p: P10 = UNSAFE p10_make(9)\n"
                "\tprint(p.a)\n"
                "\tprint(p.b)\n"
                "\tprint(p.c)\n"
                "\tprint((UNSAFE td(NEW Meters(value: 2.5))).value)\n"
                "\tprint((UNSAFE tf(NEW Ratio(value: 1.25 AS f32))).value)\n"
                "\tprint((UNSAFE ti(NEW Count(value: 41))).value)\n"
                "\tprint(UNSAFE inner_sum(NEW InnerBox(inner: NEW Inner(x: 3 AS i32, y: 4 AS i32))))\n"
                "\tprint(UNSAFE outer_sum(NEW Outer(tag: TRUE, inner: NEW Inner(x: 3 AS i32, y: 4 AS i32), tail: 5)))\n");
#if !defined(_WIN32) || !defined(_M_ARM64)
    append_text(source, sizeof source,
                "\tIMMUTABLE VALUE VARIABLE o: Outer = UNSAFE outer_make(11)\n"
                "\tprint(o.inner.x)\n"
                "\tprint(o.tail)\n");
#endif
    append_text(source, sizeof source,
                "\tprint(UNSAFE packed_outer_sum(NEW PackedOuter(tag: TRUE, inner: NEW Inner(x: 3 AS i32, y: 4 AS i32), tail: TRUE)))\n"
                "\tprint(UNSAFE outer_packed_inner_sum(NEW OuterPackedInner(tag: TRUE, inner: NEW P10(a: TRUE, b: 42, c: TRUE), tail: 5)))\n"
                "\tprint(UNSAFE packed_float_sum(NEW PackedFloat(tag: TRUE, value: 2.5 AS f32)))\n"
                "\tIMMUTABLE VALUE VARIABLE pf: PackedFloat = UNSAFE packed_float_make(3.5 AS f32)\n"
                "\tprint(pf.tag)\n"
                "\tprint(pf.value)\n"
                "\tprint(UNSAFE float_pair_sum(NEW FloatPair(a: 1.5 AS f32, b: 2.5 AS f32)))\n"
                "\tIMMUTABLE VALUE VARIABLE fp: FloatPair = UNSAFE float_pair_make(1.5 AS f32)\n"
                "\tprint(fp.a)\n"
                "\tprint(fp.b)\n"
                "\tprint(UNSAFE wrapper_int(NEW Wrapper OF integer(value: 14)))\n"
                "\tprint(UNSAFE wrapper_double(NEW Wrapper OF float(value: 2.5)))\n"
                "\tprint(UNSAFE spill_packed(1, 2, 3, 4, 5, 6, 7, 8, NEW P10(a: TRUE, b: 42, c: TRUE), TRUE, 99))\n"
                "\tprint(UNSAFE spill_float_pair(1.0, 2.0, 3.0, 4.0, 5.0, 6.0, NEW FloatPair(a: 1.5 AS f32, b: 2.5 AS f32)))\n"
                "\tprint(UNSAFE variadic_packed(NEW P10(a: TRUE, b: 42, c: TRUE), 5 AS i32, 2.0))\n"
                "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
                "\tFOR IMMUTABLE VALUE i: integer IN 0..50:\n"
                "\t\tBIND total + work() TO total\n"
                "\tEND\n"
                "\tprint(total)\n"
                "END FUNCTION main\n");
    {
        static char expected[4096];
        expected[0] = '\0';
        append_text(expected, sizeof expected,
                    "984\n"
                    "101042\n");
#if !defined(_WIN32) || !defined(_M_ARM64)
        append_text(expected, sizeof expected,
                    "true\n"
                    "7\n"
                    "true\n");
#endif
        append_text(expected, sizeof expected,
                    "200\n"
                    "101042\n"
                    "true\n"
                    "9\n"
                    "false\n"
                    "5\n"
                    "1.75\n"
                    "42\n"
                    "304\n"
                    "100333\n");
#if !defined(_WIN32) || !defined(_M_ARM64)
        append_text(expected, sizeof expected,
                    "3\n"
                    "11\n");
#endif
        append_text(expected, sizeof expected,
                    "101314\n"
                    "111071\n"
                    "8.5\n"
                    "true\n"
                    "3.5\n"
                    "4\n"
                    "1.5\n"
                    "2.5\n"
                    "42\n"
                    "7.5\n"
                    "1177\n"
                    "25\n"
                    "49\n"
                    "10050150\n");
        vm = run_source_options(source, 0, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status,
                                      vm.diagnostics);
        TEST_ASSERT_EQUAL_STRING(expected, vm.output);
    }
    jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
}

#endif /* UINTPTR_MAX >= UINT64_MAX */

static void check_rejections(void) {
    expect_error(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION f(IMMUTABLE VALUE p: Point) RETURNS IMMUTABLE VALUE "
        "integer FROM LIBRARY \"c\" SYMBOL \"f\"\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "declares no REPRESENTATION layout");
    expect_error(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION f() RETURNS IMMUTABLE VALUE Point "
        "FROM LIBRARY \"c\" SYMBOL \"f\"\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "declares no REPRESENTATION layout");
    expect_error(
        "PRIVATE STRUCTURE Inner:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Inner\n"
        "ANNOTATIONS\n"
        "\tREPRESENTATION(C)\n"
        "END\n"
        "PRIVATE STRUCTURE Outer:\n"
        "\tPUBLIC MUTABLE VALUE FIELD inner: Inner\n"
        "END STRUCTURE Outer\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION f(IMMUTABLE VALUE p: Outer) RETURNS IMMUTABLE VALUE "
        "integer FROM LIBRARY \"c\" SYMBOL \"f\"\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "structure 'Inner' at field 'inner'");
    expect_error(
        "ANNOTATIONS\n"
        "\tREPRESENTATION(RUST)\n"
        "END\n"
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "unknown REPRESENTATION layout 'RUST'");
    expect_error(
        "ANNOTATIONS\n"
        "\tREPRESENTATION(C)\n"
        "\tAND REPRESENTATION(PACKED)\n"
        "END\n"
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "declares REPRESENTATION twice");
    expect_error(
        "ANNOTATIONS\n"
        "\tREPRESENTATION(TRANSPARENT)\n"
        "END\n"
        "PRIVATE STRUCTURE Pair2:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
        "END STRUCTURE Pair2\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "must have exactly one");
    expect_error(
        "ANNOTATIONS\n"
        "\tREPRESENTATION(TRANSPARENT)\n"
        "END\n"
        "PRIVATE STRUCTURE Empty:\n"
        "END STRUCTURE Empty\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "must have exactly one");
    expect_error(
        "ANNOTATIONS\n"
        "\tREPRESENTATION(C)\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "only a structure declares a layout");
    expect_error(
        "ANNOTATIONS\n"
        "\tREPRESENTATION(C)\n"
        "END\n"
        "PRIVATE CLASS Server:\n"
        "\tPUBLIC MUTABLE VALUE FIELD port: integer\n"
        "END CLASS Server\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "only a structure declares a layout");
    expect_error(
        "ANNOTATIONS\n"
        "\tREPRESENTATION(C)\n"
        "END\n"
        "PRIVATE STRUCTURE Named:\n"
        "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
        "END STRUCTURE Named\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION f(IMMUTABLE VALUE p: Named) RETURNS IMMUTABLE VALUE "
        "integer FROM LIBRARY \"c\" SYMBOL \"f\"\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "has no foreign layout");
    expect_error(
        "ANNOTATIONS\n"
        "\tREPRESENTATION(PACKED)\n"
        "END\n"
        "PRIVATE STRUCTURE Bag:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF integer\n"
        "END STRUCTURE Bag\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION f(IMMUTABLE VALUE p: Bag) RETURNS IMMUTABLE VALUE "
        "integer FROM LIBRARY \"c\" SYMBOL \"f\"\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "has no foreign layout");
    expect_error(
        "FROM std IMPORT typing\n"
        "ANNOTATIONS\n"
        "\tREPRESENTATION(TRANSPARENT)\n"
        "END\n"
        "PRIVATE GENERIC STRUCTURE Wrapper WHERE T: "
        "typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Wrapper\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION f(IMMUTABLE VALUE p: Wrapper OF "
        "string) RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"c\" SYMBOL "
        "\"f\"\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "has no foreign layout");
    /* An ordinary structure keeps its internal semantics:
       no annotation is needed until it crosses. */
    expect_output(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE p: Point = NEW Point(x: 3, y: 4)\n"
        "\tprint(p.x + p.y)\n"
        "END FUNCTION main\n",
        "7\n");
}

void test_regression_194_structure_representation(void) {
    check_rejections();
#if UINTPTR_MAX >= UINT64_MAX
    {
        char helper[2048];
        if (resolve_helper(helper, sizeof helper) &&
            helper_loadable(helper)) {
            check_foreign_calls(helper);
        }
        /* A static binary cannot load the helper; the
           dynamic platforms cover the calls, as in
           regression 164. */
    }
#endif
}
