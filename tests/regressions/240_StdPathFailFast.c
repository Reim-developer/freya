#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "unity.h"
#include "freya/loader.h"
#include "freya/tools.h"
#include "../test_util.h"

/* Regression: an explicit FREYA_STD that did not hold the
   imported module silently fell back to the installed
   standard library, so a typo'd override ran against a
   different library than the one named and doctor
   reported ready. A non-empty FREYA_STD is now the only
   root searched: a missing directory, a file, an empty
   directory, and a partial tree all fail naming
   FREYA_STD, while a valid explicit tree still resolves
   its own modules. Doctor prints the resolved standard
   library root, package store, registry, and language
   server binary as they are, including an invalid
   explicit FREYA_STD, instead of a bare ready verdict. */

static void set_env240(const char *name, const char *value) {
#if defined(_WIN32)
    _putenv_s(name, value == NULL ? "" : value);
#else
    if (value == NULL) {
        unsetenv(name);
    } else {
        setenv(name, value, 1);
    }
#endif
}

typedef struct {
    const char *name;
    char value[4096];
    int present;
} SavedEnv240;

static void save_env240(SavedEnv240 *saved, const char *name) {
    const char *value = getenv(name);
    saved->name = name;
    saved->present = value != NULL;
    snprintf(saved->value, sizeof saved->value, "%s",
             value == NULL ? "" : value);
}

static void restore_env240(const SavedEnv240 *saved) {
    set_env240(saved->name,
               saved->present ? saved->value : NULL);
}

static int doctor240(char *out, size_t capacity) {
    char *argv[] = {(char *)"freya", (char *)"doctor", NULL};
    FILE *capture = tmpfile();
    FILE *err = tmpfile();
    int status;
    size_t got;
    TEST_ASSERT_NOT_NULL(capture);
    TEST_ASSERT_NOT_NULL(err);
    status = freya_doctor_command(2, argv, capture, err);
    fflush(capture);
    rewind(capture);
    got = fread(out, 1, capacity - 1, capture);
    out[got] = '\0';
    fclose(capture);
    fclose(err);
    return status;
}

static const char *USES_FS =
    "FROM std IMPORT fs\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tprint(1)\n"
    "END FUNCTION main\n";

void test_regression_240_std_path_fail_fast(void) {
    static const char *const saved_names[] = {
        "FREYA_STD", "FREYA_PACKAGES", "FREYA_REGISTRY",
    };
    SavedEnv240 saved[3];
    char root[512];
    char missing[1024];
    char not_a_dir[1024];
    char empty_dir[1024];
    char custom_dir[1024];
    char marker_path[2048];
    char store_path[1024];
    char registry_path[1024];
    char report[8192];
    RunResult result;
    size_t i;

    for (i = 0; i < sizeof saved_names / sizeof saved_names[0];
         i++) {
        save_env240(&saved[i], saved_names[i]);
    }
#if defined(_WIN32)
    snprintf(root, sizeof root, "freya-regression-240-%lu-%lu",
             (unsigned long)GetCurrentProcessId(),
             (unsigned long)GetTickCount());
    TEST_ASSERT_TRUE(test_make_dir(root));
#else
    snprintf(root, sizeof root, "freya-regression-240-XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(root));
#endif
    snprintf(missing, sizeof missing, "%s/missing240", root);
    snprintf(not_a_dir, sizeof not_a_dir, "%s/file240", root);
    snprintf(empty_dir, sizeof empty_dir, "%s/empty240", root);
    snprintf(custom_dir, sizeof custom_dir, "%s/custom240",
             root);
    snprintf(marker_path, sizeof marker_path,
             "%s/marker240.frey", custom_dir);
    snprintf(store_path, sizeof store_path, "%s/store240",
             root);
    snprintf(registry_path, sizeof registry_path,
             "%s/registry240", root);
    test_write_file(not_a_dir, "not a directory\n");
    TEST_ASSERT_TRUE(test_make_dir(empty_dir));
    TEST_ASSERT_TRUE(test_make_dir(custom_dir));
    test_write_file(marker_path,
                    "EXPORT FUNCTION marker240() RETURNS "
                    "IMMUTABLE VALUE integer:\n"
                    "\tRETURN 240\n"
                    "END FUNCTION marker240\n");

    /* A missing explicit root fails even though the
       installed library behind it is healthy. */
    set_env240("FREYA_STD", missing);
    result = run_source(USES_FS);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "invalid FREYA_STD"));
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, missing));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "no other standard library location was searched"));

    /* A file is not a standard library directory. */
    set_env240("FREYA_STD", not_a_dir);
    result = run_source(USES_FS);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "invalid FREYA_STD"));

    /* An existing but empty explicit tree does not fall
       back for the modules it lacks. */
    set_env240("FREYA_STD", empty_dir);
    result = run_source(USES_FS);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "module 'std::fs' not found in the standard "
        "library"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "(from FREYA_STD; no other location was searched)"));

    /* A valid explicit tree resolves its own modules, and
       only its own: the partial tree has no fs to borrow
       from the installed library. */
    set_env240("FREYA_STD", custom_dir);
    result = run_source(
        "FROM std IMPORT marker240 AS marker\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(marker::marker240())\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.output, "240"));
    result = run_source(USES_FS);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "(from FREYA_STD; no other location was searched)"));

    /* A hostile value cannot forge diagnostic or doctor
       lines through an embedded newline. */
    set_env240("FREYA_STD", "/missing240\n= note: forged240");
    result = run_source(USES_FS);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NULL(
        strstr(result.diagnostics, "\n= note: forged240"));
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "invalid FREYA_STD"));

    /* Doctor under an invalid explicit override fails and
       prints every resolved path with its state. */
    set_env240("FREYA_STD", missing);
    set_env240("FREYA_PACKAGES", store_path);
    set_env240("FREYA_REGISTRY", registry_path);
    TEST_ASSERT_EQUAL_INT(
        1, doctor240(report, sizeof report));
    TEST_ASSERT_NOT_NULL(
        strstr(report, "standard library: invalid "
                       "FREYA_STD"));
    TEST_ASSERT_NOT_NULL(strstr(report, missing));
    TEST_ASSERT_NOT_NULL(strstr(report, "package store: "));
    TEST_ASSERT_NOT_NULL(strstr(report, store_path));
    TEST_ASSERT_NOT_NULL(strstr(
        report, "(from FREYA_PACKAGES; does not exist yet)"));
    TEST_ASSERT_NOT_NULL(strstr(report, "registry: "));
    TEST_ASSERT_NOT_NULL(strstr(report, registry_path));
    TEST_ASSERT_NOT_NULL(strstr(
        report, "(from FREYA_REGISTRY; does not exist)"));
    TEST_ASSERT_NOT_NULL(strstr(report, "language server: "));
    TEST_ASSERT_NOT_NULL(strstr(
        report, "doctor: 1 required check(s) failed"));
    TEST_ASSERT_NULL(strstr(report, "doctor: ready"));

    /* Doctor with no explicit override prints the same
       resolved paths, an unset registry as unset, and a
       final line that agrees with the exit status. */
    set_env240("FREYA_STD", NULL);
    set_env240("FREYA_REGISTRY", NULL);
    {
        int status = doctor240(report, sizeof report);
        TEST_ASSERT_NOT_NULL(
            strstr(report, "standard library: "));
        TEST_ASSERT_NOT_NULL(
            strstr(report, "package store: "));
        TEST_ASSERT_NOT_NULL(strstr(report, store_path));
        TEST_ASSERT_NOT_NULL(strstr(
            report, "registry: not set (FREYA_REGISTRY "
                    "is unset;"));
        TEST_ASSERT_NOT_NULL(
            strstr(report, "language server: "));
        if (status == 0) {
            TEST_ASSERT_NOT_NULL(
                strstr(report, "doctor: ready"));
        } else {
            TEST_ASSERT_NOT_NULL(strstr(
                report, "required check(s) failed"));
        }
    }

    for (i = 0; i < sizeof saved_names / sizeof saved_names[0];
         i++) {
        restore_env240(&saved[i]);
    }
    remove(marker_path);
    remove(not_a_dir);
#if defined(_WIN32)
    _rmdir(custom_dir);
    _rmdir(empty_dir);
    _rmdir(root);
#else
    rmdir(custom_dir);
    rmdir(empty_dir);
    rmdir(root);
#endif
}
