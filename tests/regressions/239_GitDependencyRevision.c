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
#include <sys/stat.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "unity.h"
#include "freya/core.h"
#include "freya/deps_file.h"
#include "freya/tools.h"
#include "../test_util.h"

/* Regression: a git dependency that named neither a tag
   nor a rev tracked the remote default branch, so the
   same deps.frey resolved to whatever that branch held
   on the day of the install and the lock recorded a
   source with no revision at all. A git dependency now
   names exactly one of tag:, rev:, or branch: -- a
   branch is written out, main included -- and naming
   none or more than one is an analysis error. The host
   holds a manifest assembled from literals to the same
   rule, freya pkg add requires exactly one of --tag,
   --rev, or --branch and records the branch it was
   given, and a pinned branch installs and locks as
   git:<url>@<branch> exactly as a tag or rev does. */

static int change_dir(const char *path) {
#if defined(_WIN32)
    return _chdir(path) == 0;
#else
    return chdir(path) == 0;
#endif
}

static int path_exists(const char *path) {
#if defined(_WIN32)
    return _access(path, 0) == 0;
#else
    return access(path, F_OK) == 0;
#endif
}

static int write_text(const char *path, const char *text) {
    FILE *file = fopen(path, "wb");
    if (file == NULL) return 0;
    if (fputs(text, file) == EOF) {
        fclose(file);
        return 0;
    }
    return fclose(file) == 0;
}

static int read_text(const char *path, char *buffer,
                     size_t capacity) {
    size_t length;
    FILE *file = fopen(path, "rb");
    if (file == NULL) return 0;
    length = fread(buffer, 1, capacity - 1, file);
    fclose(file);
    buffer[length] = '\0';
    return 1;
}

static int stream_contains(FILE *stream, const char *needle) {
    char buffer[8192];
    size_t length;
    fflush(stream);
    rewind(stream);
    length = fread(buffer, 1, sizeof buffer - 1, stream);
    buffer[length] = '\0';
    return strstr(buffer, needle) != NULL;
}

#define DEPS_HEAD                                                  \
    "FROM std IMPORT deps\n"                                       \
    "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: "                 \
    "deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"        \
    "\td.package(\"app\", version: \"0.1.0\")\n"

#define GIT_DEP(options)                                           \
    DEPS_HEAD                                                      \
    "\tIMMUTABLE VALUE VARIABLE greeter: deps::Dependency = "      \
    "d.git(\"greeter\", \"https://example.com/greeter.git\""        \
    options ")\n"                                                  \
    "\tRETURN d.manifest(ARRAY greeter END)\n"                      \
    "END FUNCTION manifest\n"

typedef struct {
    int status;
    char diagnostics[4096];
    FreyaDepsManifest manifest;
} Analysis;

static Analysis analyze(const char *source) {
    Analysis result;
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    size_t i;
    size_t used = 0;
    memset(&result, 0, sizeof result);
    TEST_ASSERT_TRUE(
        write_text("analysis/deps.frey", source));
    freya_diag_init(&diags);
    result.status = freya_analyze_deps_file(
        arena, "analysis/deps.frey", &result.manifest,
        &diags);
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

static void expect_pinned(const char *source,
                          const char *revision) {
    Analysis result = analyze(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_INT(
        1, (int)result.manifest.dependency_count);
    TEST_ASSERT_EQUAL_INT(
        FREYA_DEPENDENCY_GIT,
        result.manifest.dependencies[0].kind);
    TEST_ASSERT_EQUAL_STRING(
        revision, result.manifest.dependencies[0].rev);
    freya_deps_manifest_free(&result.manifest);
}

static void expect_refused(const char *source,
                           const char *needle) {
    Analysis result = analyze(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status, needle);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle),
        result.diagnostics);
    freya_deps_manifest_free(&result.manifest);
}

static const char *APP_DEPS =
    "FROM std IMPORT deps\n"
    "\n"
    "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: "
    "deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
    "\td.package(\"app\", version: \"0.1.0\")\n"
    "\tRETURN d.manifest(ARRAY END)\n"
    "END FUNCTION manifest\n";

static const char *BUILD_FILE =
    "FROM std IMPORT build\n"
    "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: "
    "build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
    "\tIMMUTABLE VALUE VARIABLE app: build::Target = "
    "b.freya_test(\"app\", entry: \"src/main.frey\")\n"
    "\tRETURN b.graph(ARRAY app END)\n"
    "END FUNCTION targets\n";

static const char *GREETER_DEPS =
    "FROM std IMPORT deps\n"
    "\n"
    "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: "
    "deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
    "\td.package(\"greeter\", version: \"0.1.0\")\n"
    "\tRETURN d.manifest(ARRAY END)\n"
    "END FUNCTION manifest\n";

/* The git dependency path shells out to the system git,
   and some test environments have no git installed.
   There the pinned add fails at the clone and restores
   deps.frey, which still pins the refusal half of this
   regression; the install and lock run where git
   exists. */
static int git_available(void) {
#if defined(_WIN32)
    return system("git --version > NUL 2>&1") == 0;
#else
    return system("git --version >/dev/null 2>&1") == 0;
#endif
}

/* A local upstream repository carrying the greeter
   package at its root, on branch main: the explicit
   branch shape with no network. The paths are this
   test's own, with no spaces or shell syntax, so
   system() is safe here. */
static void make_upstream(void) {
    TEST_ASSERT_TRUE(test_make_dir("upstream"));
    TEST_ASSERT_TRUE(
        write_text("upstream/deps.frey", GREETER_DEPS));
    TEST_ASSERT_TRUE(write_text(
        "upstream/mod.frey",
        "EXPORT FUNCTION greet() RETURNS IMMUTABLE VALUE "
        "string:\n"
        "\tRETURN \"hello, greeter\"\n"
        "END FUNCTION greet\n"));
    TEST_ASSERT_EQUAL_INT(
        0, system("git init -q -b main upstream"));
    TEST_ASSERT_EQUAL_INT(
        0, system("git -C upstream config user.email "
                  "regression@example.com"));
    TEST_ASSERT_EQUAL_INT(
        0, system("git -C upstream config user.name "
                  "Regression"));
    TEST_ASSERT_EQUAL_INT(
        0, system("git -C upstream add -A"));
    TEST_ASSERT_EQUAL_INT(
        0, system("git -C upstream commit -qm fixture"));
}

void test_regression_239_git_dependency_revision(void) {
    char root[256];
    char before[4096];
    char after[4096];
    FILE *out = tmpfile();
    FILE *err = tmpfile();
    char *add_unpinned[] = {"freya", "pkg", "add", "greeter",
                            "--git", "../upstream", NULL};
    char *add_conflicting[] = {
        "freya", "pkg", "add", "greeter", "--git",
        "../upstream", "--branch", "main", "--tag",
        "v0.1.0", NULL};
    char *add_branch[] = {"freya", "pkg", "add", "greeter",
                          "--git", "../upstream",
                          "--branch", "main", NULL};
    char *install[] = {"freya", "pkg", "install", NULL};

    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(err);
#if defined(_WIN32)
    snprintf(root, sizeof root,
             "freya-regression-git-revision-%lu-%lu",
             (unsigned long)GetCurrentProcessId(),
             (unsigned long)GetTickCount());
    TEST_ASSERT_TRUE(test_make_dir(root));
#else
    snprintf(root, sizeof root,
             "freya-regression-git-revision-XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(root));
#endif
    TEST_ASSERT_TRUE(change_dir(root));
    TEST_ASSERT_TRUE(test_make_dir("analysis"));

    /* Each pin alone is a complete declaration, the
       branch main included; an empty spelling beside a
       named pin names nothing. */
    expect_pinned(GIT_DEP(", branch: \"main\""), "main");
    expect_pinned(GIT_DEP(", tag: \"v0.1.0\""), "v0.1.0");
    expect_pinned(GIT_DEP(", rev: \"0123abc\""), "0123abc");
    expect_pinned(
        GIT_DEP(", tag: EMPTY STRING, branch: \"main\""),
        "main");

    /* Naming none is refused, however it is spelled:
       omitted, or written empty. */
    expect_refused(GIT_DEP(""),
                   "declares no tag, rev, or branch");
    expect_refused(GIT_DEP(", tag: EMPTY STRING"),
                   "declares no tag, rev, or branch");
    expect_refused(GIT_DEP(", branch: EMPTY STRING"),
                   "declares no tag, rev, or branch");
    expect_refused(
        GIT_DEP(", subdir: \"libs/greeter\""),
        "declares no tag, rev, or branch");

    /* Naming more than one is refused, in every
       combination. */
    expect_refused(
        GIT_DEP(", tag: \"v1\", rev: \"0123abc\""),
        "more than one of tag:, rev:, and branch:");
    expect_refused(
        GIT_DEP(", tag: \"v1\", branch: \"main\""),
        "more than one of tag:, rev:, and branch:");
    expect_refused(
        GIT_DEP(", rev: \"0123abc\", branch: \"main\""),
        "more than one of tag:, rev:, and branch:");
    expect_refused(
        GIT_DEP(", tag: \"v1\", rev: \"0123abc\", "
                "branch: \"main\""),
        "more than one of tag:, rev:, and branch:");

    /* A manifest assembled from literals is held to the
       same rule host-side: an empty rev field is an
       unpinned git dependency, a named one is pinned. */
    expect_refused(
        DEPS_HEAD
        "\tRETURN NEW deps::Manifest(name: \"app\", "
        "version: \"0.1.0\", dependencies: ARRAY NEW "
        "deps::Dependency(name: \"greeter\", kind: \"git\", "
        "constraint: EMPTY STRING, path: EMPTY STRING, "
        "git: \"https://example.com/greeter.git\", rev: "
        "EMPTY STRING, subdir: EMPTY STRING) END)\n"
        "END FUNCTION manifest\n",
        "declares no tag, rev, or branch");
    expect_pinned(
        DEPS_HEAD
        "\tRETURN NEW deps::Manifest(name: \"app\", "
        "version: \"0.1.0\", dependencies: ARRAY NEW "
        "deps::Dependency(name: \"greeter\", kind: \"git\", "
        "constraint: EMPTY STRING, path: EMPTY STRING, "
        "git: \"https://example.com/greeter.git\", rev: "
        "\"main\", subdir: EMPTY STRING) END)\n"
        "END FUNCTION manifest\n",
        "main");

    /* A hostile branch spelling is refused at analysis
       like a hostile rev: a leading '-' would be read
       by git as an option, and whitespace has no place
       in a ref name. */
    expect_refused(GIT_DEP(", branch: \"-upload-pack=x\""),
                   "not a valid git revision");
    expect_refused(GIT_DEP(", branch: \"a b\""),
                   "not a valid git revision");

    if (git_available()) {
        make_upstream();
    }
    TEST_ASSERT_TRUE(test_make_dir("app"));
    TEST_ASSERT_TRUE(change_dir("app"));
    TEST_ASSERT_TRUE(write_text("deps.frey", APP_DEPS));
    TEST_ASSERT_TRUE(write_text("build.frey", BUILD_FILE));
    TEST_ASSERT_TRUE(
        read_text("deps.frey", before, sizeof before));
#if defined(_WIN32)
    _putenv_s("FREYA_PACKAGES", "../store");
#else
    setenv("FREYA_PACKAGES", "../store", 1);
#endif

    /* pkg add with no pin is a usage error and records
       nothing; a conflicting pin is refused the same
       way. */
    TEST_ASSERT_EQUAL_INT(
        2, freya_pkg_command(6, add_unpinned, out, err));
    TEST_ASSERT_TRUE(stream_contains(
        err, "exactly one of --tag, --rev, or --branch"));
    TEST_ASSERT_TRUE(
        read_text("deps.frey", after, sizeof after));
    TEST_ASSERT_EQUAL_STRING(before, after);
    TEST_ASSERT_FALSE(path_exists("freya.lock"));
    TEST_ASSERT_EQUAL_INT(
        2, freya_pkg_command(10, add_conflicting, out, err));
    TEST_ASSERT_TRUE(
        read_text("deps.frey", after, sizeof after));
    TEST_ASSERT_EQUAL_STRING(before, after);
    TEST_ASSERT_FALSE(path_exists("freya.lock"));

    if (!git_available()) {
        /* No git to clone with: the pinned add fails at
           the clone and deps.frey is restored byte for
           byte with no success line and no lock. */
        TEST_ASSERT_NOT_EQUAL_INT(
            0, freya_pkg_command(8, add_branch, out, err));
        TEST_ASSERT_TRUE(
            read_text("deps.frey", after, sizeof after));
        TEST_ASSERT_EQUAL_STRING(before, after);
        TEST_ASSERT_FALSE(
            stream_contains(out, "added greeter"));
        TEST_ASSERT_FALSE(path_exists("freya.lock"));
        TEST_ASSERT_TRUE(change_dir("../.."));
#if defined(_WIN32)
        _putenv_s("FREYA_PACKAGES", "");
#else
        unsetenv("FREYA_PACKAGES");
#endif
        fclose(out);
        fclose(err);
        return;
    }

    /* The explicit branch add records branch: "main",
       installs the package, and locks the branch as the
       source revision. */
    TEST_ASSERT_EQUAL_INT(
        0, freya_pkg_command(8, add_branch, out, err));
    TEST_ASSERT_TRUE(stream_contains(out, "added greeter"));
    TEST_ASSERT_TRUE(
        read_text("deps.frey", after, sizeof after));
    TEST_ASSERT_NOT_NULL(
        strstr(after, "branch: \"main\""));
    TEST_ASSERT_TRUE(
        read_text("freya.lock", after, sizeof after));
    TEST_ASSERT_NOT_NULL(strstr(
        after, "greeter\t0.1.0\tgit:../upstream@main\t"
               "sha256:"));
    TEST_ASSERT_TRUE(
        path_exists("../store/greeter@0.1.0/mod.frey"));

    /* Installing again from the recorded declaration
       reproduces the same lock. */
    TEST_ASSERT_EQUAL_INT(
        0, freya_pkg_command(3, install, out, err));
    TEST_ASSERT_TRUE(
        read_text("freya.lock", after, sizeof after));
    TEST_ASSERT_NOT_NULL(strstr(
        after, "greeter\t0.1.0\tgit:../upstream@main\t"
               "sha256:"));

    /* A branch spelling that is shell syntax is one
       argv element to git checkout, never a shell: the
       install fails and nothing it names is created. */
    TEST_ASSERT_TRUE(change_dir(".."));
    TEST_ASSERT_TRUE(test_make_dir("hostile"));
    TEST_ASSERT_TRUE(change_dir("hostile"));
    TEST_ASSERT_TRUE(write_text(
        "deps.frey",
        DEPS_HEAD
        "\tIMMUTABLE VALUE VARIABLE greeter: "
        "deps::Dependency = d.git(\"greeter\", "
        "\"../upstream\", branch: \"$(touch pwned)\")\n"
        "\tRETURN d.manifest(ARRAY greeter END)\n"
        "END FUNCTION manifest\n"));
    TEST_ASSERT_TRUE(write_text("build.frey", BUILD_FILE));
    TEST_ASSERT_NOT_EQUAL_INT(
        0, freya_pkg_command(3, install, out, err));
    TEST_ASSERT_FALSE(path_exists("pwned"));
    TEST_ASSERT_FALSE(path_exists("../pwned"));

    TEST_ASSERT_TRUE(change_dir("../.."));
#if defined(_WIN32)
    _putenv_s("FREYA_PACKAGES", "");
#else
    unsetenv("FREYA_PACKAGES");
#endif
    fclose(out);
    fclose(err);
}
