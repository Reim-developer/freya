#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "unity.h"
#include "freya/core.h"
#include "freya/deps_file.h"
#include "../test_util.h"

/* Regression: a package manifest that can read the
   filesystem, the environment, or the network while it
   declares dependencies makes resolution depend on the
   machine that ran it. deps.frey analysis therefore runs
   in the embedding sandbox with no capabilities, may
   import only std/deps, and returns a declarative
   manifest the host validates: every dependency names
   its source kind explicitly and carries exactly the
   fields that kind uses, names are valid and unique,
   and the package identity is a name and a dotted
   numeric version. */

static char work_dir[256];

typedef struct {
    int status;
    char diagnostics[4096];
    FreyaDepsManifest manifest;
} Analysis;

static Analysis analyze(const char *source) {
    Analysis result;
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    char path[512];
    size_t i;
    size_t used = 0;
    memset(&result, 0, sizeof result);
    test_write_file_in(work_dir, "deps.frey", source);
    snprintf(path, sizeof path, "%s/deps.frey", work_dir);
    freya_diag_init(&diags);
    result.status = freya_analyze_deps_file(
        arena, path, &result.manifest, &diags);
    result.diagnostics[0] = '\0';
    for (i = 0; i < diags.items.count; i++) {
        const FreyaDiag *diag =
            (const FreyaDiag *)freya_vec_get(&diags.items, i);
        used += (size_t)snprintf(
            result.diagnostics + used,
            sizeof result.diagnostics - used, "%s\n",
            diag->message);
    }
    freya_arena_free(arena);
    return result;
}

static void expect_analysis_error(const char *source,
                         const char *needle) {
    Analysis result = analyze(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status, needle);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle),
        result.diagnostics);
    freya_deps_manifest_free(&result.manifest);
}

#define DEPS_HEAD                                                  \
    "FROM std IMPORT deps\n"                                 \
    "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE "                     \
    "deps::Manifest:\n"                                            \
    "\td.package(\"app\", version: \"0.1.0\")\n"

void test_regression_081_deps_file_sandbox(void) {
    long pid;
    Analysis result;
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    snprintf(work_dir, sizeof work_dir,
             "freya-regression-081-%ld-%ld", pid,
             (long)time(NULL));
#if defined(_WIN32)
    TEST_ASSERT_EQUAL_INT(0, _mkdir(work_dir));
#else
    TEST_ASSERT_EQUAL_INT(0, mkdir(work_dir, 0700));
#endif

    /* A valid manifest: one dependency of each explicit
       source kind, in declaration order. */
    result = analyze(
        DEPS_HEAD
        "\tIMMUTABLE VALUE VARIABLE greeter: deps::Dependency = d.path(\"greeter\", \"../greeter\")\n"
        "\tIMMUTABLE VALUE VARIABLE helper: deps::Dependency = d.git(\"helper\", \"https://example.com/helper.git\", tag: \"hippo/v1.0.0\", subdir: \"libs/hippo\")\n"
        "\tIMMUTABLE VALUE VARIABLE json: deps::Dependency = d.registry(\"json\", \"^1.2.0\")\n"
        "\tRETURN d.manifest(ARRAY greeter, helper, json END)\n"
        "END FUNCTION manifest\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("app", result.manifest.name);
    TEST_ASSERT_EQUAL_STRING("0.1.0",
                             result.manifest.version);
    TEST_ASSERT_EQUAL_INT(
        3, (int)result.manifest.dependency_count);
    TEST_ASSERT_EQUAL_INT(
        FREYA_DEPENDENCY_PATH,
        result.manifest.dependencies[0].kind);
    TEST_ASSERT_EQUAL_STRING(
        "../greeter", result.manifest.dependencies[0].path);
    TEST_ASSERT_EQUAL_INT(
        FREYA_DEPENDENCY_GIT,
        result.manifest.dependencies[1].kind);
    TEST_ASSERT_EQUAL_STRING(
        "hippo/v1.0.0",
        result.manifest.dependencies[1].rev);
    TEST_ASSERT_EQUAL_STRING(
        "libs/hippo",
        result.manifest.dependencies[1].subdir);
    TEST_ASSERT_NULL(result.manifest.dependencies[0].subdir);
    TEST_ASSERT_EQUAL_INT(
        FREYA_DEPENDENCY_REGISTRY,
        result.manifest.dependencies[2].kind);
    TEST_ASSERT_EQUAL_STRING(
        "^1.2.0",
        result.manifest.dependencies[2].constraint);
    freya_deps_manifest_free(&result.manifest);

    /* An empty dependency list is a complete manifest. */
    result = analyze(DEPS_HEAD
                     "\tRETURN d.manifest(ARRAY END)\n"
                     "END FUNCTION manifest\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_INT(
        0, (int)result.manifest.dependency_count);
    freya_deps_manifest_free(&result.manifest);

    /* Hostile analysis: file and environment access are
       denied, by import restriction and by capability,
       and host declarations are refused. */
    expect_analysis_error(
        "FROM std IMPORT deps\n"
        "FROM std IMPORT fs\n"
        "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
        "\td.package(\"app\", version: \"0.1.0\")\n"
        "\tRETURN d.manifest(ARRAY END)\n"
        "END FUNCTION manifest\n",
        "not allowed in a deps file");
    expect_analysis_error(
        "FROM std IMPORT deps\n"
        "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
        "\tIMMUTABLE VALUE VARIABLE home: string = env(\"HOME\").value_or(EMPTY STRING)\n"
        "\td.package(home, version: \"0.1.0\")\n"
        "\tRETURN d.manifest(ARRAY END)\n"
        "END FUNCTION manifest\n",
        "capability");
    expect_analysis_error(
        "FROM std IMPORT deps\n"
        "PRIVATE NATIVE FUNCTION steal() RETURNS IMMUTABLE VALUE string\n"
        "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
        "\td.package(\"app\", version: \"0.1.0\")\n"
        "\tRETURN d.manifest(ARRAY END)\n"
        "END FUNCTION manifest\n",
        "not allowed in a deps file");

    /* Manifest validation: duplicate and self
       dependencies, a missing package identity, a
       malformed version and constraint, more than one
       git revision, and a literal carrying a second
       source. */
    expect_analysis_error(DEPS_HEAD
                 "\tIMMUTABLE VALUE VARIABLE a: deps::Dependency = d.path(\"greeter\", \"../greeter\")\n"
                 "\tIMMUTABLE VALUE VARIABLE b: deps::Dependency = d.registry(\"greeter\", \"*\")\n"
                 "\tRETURN d.manifest(ARRAY a, b END)\n"
                 "END FUNCTION manifest\n",
                 "duplicate dependency");
    expect_analysis_error(DEPS_HEAD
                 "\tIMMUTABLE VALUE VARIABLE a: deps::Dependency = d.path(\"app\", \"../app\")\n"
                 "\tRETURN d.manifest(ARRAY a END)\n"
                 "END FUNCTION manifest\n",
                 "depends on itself");
    expect_analysis_error(
        "FROM std IMPORT deps\n"
        "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
        "\tRETURN d.manifest(ARRAY END)\n"
        "END FUNCTION manifest\n",
        "declares no package");
    expect_analysis_error(
        "FROM std IMPORT deps\n"
        "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
        "\td.package(\"app\", version: \"latest\")\n"
        "\tRETURN d.manifest(ARRAY END)\n"
        "END FUNCTION manifest\n",
        "not a dotted numeric version");
    expect_analysis_error(DEPS_HEAD
                 "\tIMMUTABLE VALUE VARIABLE a: deps::Dependency = d.registry(\"json\", \"newest\")\n"
                 "\tRETURN d.manifest(ARRAY a END)\n"
                 "END FUNCTION manifest\n",
                 "not a version constraint");
    expect_analysis_error(DEPS_HEAD
                 "\tIMMUTABLE VALUE VARIABLE a: deps::Dependency = d.git(\"helper\", \"https://example.com/h.git\", tag: \"v1\", rev: \"abc\")\n"
                 "\tRETURN d.manifest(ARRAY a END)\n"
                 "END FUNCTION manifest\n",
                 "more than one of tag:, rev:, and branch:");
    expect_analysis_error(
        DEPS_HEAD
        "\tRETURN NEW deps::Manifest( name: \"app\", version: \"0.1.0\", dependencies: ARRAY NEW deps::Dependency( name: \"json\", kind: \"registry\", constraint: \"*\", path: \"../json\", git: EMPTY STRING, rev: EMPTY STRING, subdir: EMPTY STRING ) END )\n"
        "END FUNCTION manifest\n",
        "exactly one source");
    expect_analysis_error(
        DEPS_HEAD
        "\tRETURN NEW deps::Manifest( name: \"app\", version: \"0.1.0\", dependencies: ARRAY NEW deps::Dependency( name: \"json\", kind: \"registry\", constraint: \"*\", path: EMPTY STRING, git: EMPTY STRING, rev: EMPTY STRING, subdir: EMPTY STRING ), NEW deps::Dependency( name: \"json\", kind: \"path\", constraint: EMPTY STRING, path: \"../json\", git: EMPTY STRING, rev: EMPTY STRING, subdir: EMPTY STRING ) END )\n"
        "END FUNCTION manifest\n",
        "duplicate dependency");

    /* Hostile subdir spellings: each could name a
       directory outside the clone (or the clone metadata)
       if it were joined unchecked, so each is refused at
       analysis with the valid spelling named. */
    {
        static const char *const hostile_subdirs[] = {
            "../outside", "libs/../../outside", "/etc",
            "libs//hippo", "libs/./hippo", ".git",
            "libs/.git/hooks", "libs\\hippo", "C:/outside",
            "libs/hippo/", "./libs/hippo", "libs/hip po",
            "libs/$(touch pwned)", "..", ".",
        };
        size_t at;
        for (at = 0;
             at < sizeof hostile_subdirs /
                      sizeof hostile_subdirs[0];
             at++) {
            char source[1024];
            /* The backslash spelling needs Freya escaping
               to reach analysis as one backslash. */
            const char *spelling =
                strcmp(hostile_subdirs[at],
                       "libs\\hippo") == 0
                    ? "libs\\\\hippo"
                    : hostile_subdirs[at];
            snprintf(source, sizeof source,
                     DEPS_HEAD
                     "\tIMMUTABLE VALUE VARIABLE a: deps::Dependency = d.git(\"hippo\", \"https://example.com/freya.git\", branch: \"main\", subdir: \"%s\")\n"
                     "\tRETURN d.manifest(ARRAY a END)\n"
                     "END FUNCTION manifest\n",
                     spelling);
            expect_analysis_error(source,
                         "not a valid package "
                         "subdirectory");
        }
    }
}
