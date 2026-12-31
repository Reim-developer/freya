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
#include <direct.h>
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "unity.h"
#include "freya/tools.h"
#include "../test_util.h"

/* Regression: freya pkg add rewrote deps.frey and printed
   "added <name>" before installing, so a git dependency
   whose tag does not exist on the remote left the project
   declaring a dependency it could not install or build
   against, after being told the add succeeded. The add is
   atomic now: a failed install restores deps.frey byte for
   byte, prints no success line, and the checkout failure
   names the ref and says to check that the tag, rev,
   or branch exists on the remote. The same add with
   the real tag then succeeds, which the partial state used to prevent
   ("already declared"). */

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

static const char *DEPS_FILE =
    "FROM std IMPORT deps\n"
    "\n"
    "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
    "\td.package(\"app\", version: \"0.1.0\")\n"
    "\tRETURN d.manifest(ARRAY END)\n"
    "END FUNCTION manifest\n";

static const char *BUILD_FILE =
    "FROM std IMPORT build\n"
    "\n"
    "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
    "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"src/main.frey\")\n"
    "\tRETURN b.graph(ARRAY app END)\n"
    "END FUNCTION targets\n";

static const char *HIPPO_DEPS =
    "FROM std IMPORT deps\n"
    "\n"
    "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
    "\td.package(\"hippo\", version: \"0.1.0\")\n"
    "\tRETURN d.manifest(ARRAY END)\n"
    "END FUNCTION manifest\n";

/* The git dependency path shells out to the system git,
   and some test environments (the FreeBSD tier-2 VM) have
   no git installed. There the clone itself fails, which
   still pins the atomicity half of this regression; the
   checkout diagnostic and the successful retry run where
   git exists. */
static int git_available(void) {
#if defined(_WIN32)
    return system("git --version > NUL 2>&1") == 0;
#else
    return system("git --version >/dev/null 2>&1") == 0;
#endif
}

/* A local upstream repository carrying libs/hippo, tagged
   hippo/v0.1.0: the package consumer shape with no network.
   The paths are this test's own, with no spaces or shell
   syntax, so system() is safe here. */
static void make_upstream(void) {
    TEST_ASSERT_TRUE(test_make_dir("upstream"));
    TEST_ASSERT_TRUE(test_make_dir("upstream/libs"));
    TEST_ASSERT_TRUE(test_make_dir("upstream/libs/hippo"));
    TEST_ASSERT_TRUE(
        write_text("upstream/libs/hippo/deps.frey",
                   HIPPO_DEPS));
    TEST_ASSERT_TRUE(write_text(
        "upstream/libs/hippo/mod.frey",
        "EXPORT FUNCTION greet() RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"hello, hippo\"\n"
        "END FUNCTION greet\n"));
    TEST_ASSERT_EQUAL_INT(
        0, system("git init -q upstream"));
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
    TEST_ASSERT_EQUAL_INT(
        0, system("git -C upstream tag hippo/v0.1.0"));
}

void test_regression_105_pkg_add_atomic(void) {
    char root[256];
    char before[4096];
    char after[4096];
    FILE *out = tmpfile();
    FILE *err = tmpfile();
    char *add_bad_tag[] = {"freya", "pkg", "add", "hippo",
                           "--git", "../upstream",
                           "--tag", "hippo/v9.9.9",
                           "--subdir", "libs/hippo", NULL};
    char *add_good_tag[] = {"freya", "pkg", "add", "hippo",
                            "--git", "../upstream",
                            "--tag", "hippo/v0.1.0",
                            "--subdir", "libs/hippo", NULL};

    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(err);
#if defined(_WIN32)
    snprintf(root, sizeof root,
             "freya-regression-pkg-add-%lu-%lu",
             (unsigned long)GetCurrentProcessId(),
             (unsigned long)GetTickCount());
    TEST_ASSERT_TRUE(test_make_dir(root));
#else
    snprintf(root, sizeof root,
             "freya-regression-pkg-add-XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(root));
#endif
    TEST_ASSERT_TRUE(change_dir(root));
#if defined(_WIN32)
    _putenv_s("FREYA_PACKAGES", "../store");
#else
    setenv("FREYA_PACKAGES", "../store", 1);
#endif
    if (git_available()) {
        make_upstream();
    }
    TEST_ASSERT_TRUE(test_make_dir("app"));
    TEST_ASSERT_TRUE(change_dir("app"));
    TEST_ASSERT_TRUE(write_text("deps.frey", DEPS_FILE));
    TEST_ASSERT_TRUE(write_text("build.frey", BUILD_FILE));
    TEST_ASSERT_TRUE(
        read_text("deps.frey", before, sizeof before));

    if (!git_available()) {
        /* No git to clone with: the add fails at the clone,
           and deps.frey is still restored byte for byte
           with no success line and no lock. */
        TEST_ASSERT_NOT_EQUAL_INT(
            0, freya_pkg_command(10, add_bad_tag, out, err));
        TEST_ASSERT_TRUE(
            read_text("deps.frey", after, sizeof after));
        TEST_ASSERT_EQUAL_STRING(before, after);
        TEST_ASSERT_FALSE(stream_contains(out, "added hippo"));
        TEST_ASSERT_FALSE(path_exists("freya.lock"));
        TEST_ASSERT_TRUE(stream_contains(
            err, "git clone failed for hippo"));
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

    /* The tag does not exist on the remote: the add fails,
       deps.frey is byte for byte what it was, no success
       line is printed, no lock is written, and the
       diagnostic names the ref and the likely cause. */
    TEST_ASSERT_NOT_EQUAL_INT(
        0, freya_pkg_command(10, add_bad_tag, out, err));
    TEST_ASSERT_TRUE(
        read_text("deps.frey", after, sizeof after));
    TEST_ASSERT_EQUAL_STRING(before, after);
    TEST_ASSERT_FALSE(stream_contains(out, "added hippo"));
    TEST_ASSERT_FALSE(path_exists("freya.lock"));
    TEST_ASSERT_TRUE(stream_contains(err, "E1105"));
    TEST_ASSERT_TRUE(
        stream_contains(err, "git checkout hippo/v9.9.9"));
    TEST_ASSERT_TRUE(stream_contains(
        err, "check that the tag, rev, or branch "
             "'hippo/v9.9.9' "
             "exists on the remote"));

    /* Retrying with the tag that exists succeeds: the
       rollback left no half-declared dependency behind. */
    TEST_ASSERT_EQUAL_INT(
        0, freya_pkg_command(10, add_good_tag, out, err));
    TEST_ASSERT_TRUE(stream_contains(out, "added hippo"));
    TEST_ASSERT_TRUE(
        read_text("deps.frey", after, sizeof after));
    TEST_ASSERT_NOT_NULL(
        strstr(after, "tag: \"hippo/v0.1.0\""));
    TEST_ASSERT_TRUE(
        path_exists("../store/hippo@0.1.0/mod.frey"));
    TEST_ASSERT_FALSE(path_exists("vendor"));
    TEST_ASSERT_TRUE(path_exists("freya.lock"));

    TEST_ASSERT_TRUE(change_dir("../.."));
#if defined(_WIN32)
    _putenv_s("FREYA_PACKAGES", "");
#else
    unsetenv("FREYA_PACKAGES");
#endif
    fclose(out);
    fclose(err);
}
