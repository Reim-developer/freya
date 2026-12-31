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

/* Regression: a git dependency's URL and rev from deps.frey
   were interpolated into a shell command
   (git clone --quiet "<url>" "<dir>"), so a manifest cloned
   from a stranger executed whatever the URL spelled --
   command substitution inside double quotes still expands
   in a POSIX shell, and a URL starting with '-' was parsed
   by git as an option (--upload-pack=...). The clone and
   checkout run with an explicit argv and no shell now, the
   URL follows a -- separator, and manifest validation
   refuses a URL or rev that starts with '-' or carries
   whitespace or control characters. Nothing a manifest
   spells is executed; the install simply fails. */

#if defined(_WIN32)

#endif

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

static const char *BUILD_FILE =
    "FROM std IMPORT build\n"
    "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
    "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"src/main.frey\")\n"
    "\tRETURN b.graph(ARRAY app END)\n"
    "END FUNCTION targets\n";

/* One hostile manifest: install must fail and the marker
   the payload names must not exist. */
static void expect_install_refused(const char *deps,
                                   const char *marker) {
    char *argv[] = {"freya", "pkg", "install", NULL};
    FILE *out = tmpfile();
    FILE *err = tmpfile();
    int status;
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(err);
    TEST_ASSERT_TRUE(write_text("deps.frey", deps));
    status = freya_pkg_command(3, argv, out, err);
    TEST_ASSERT_NOT_EQUAL_INT(0, status);
    TEST_ASSERT_FALSE(path_exists(marker));
    fclose(out);
    fclose(err);
}

void test_regression_098_pkg_git_shell_injection(void) {
    char root[256];
#if defined(_WIN32)
    snprintf(root, sizeof root, "freya-pkg-git-%lu-%lu",
             (unsigned long)GetCurrentProcessId(),
             (unsigned long)GetTickCount());
    TEST_ASSERT_TRUE(test_make_dir(root));
#else
    snprintf(root, sizeof root, "freya-pkg-git-XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(root));
#endif
    TEST_ASSERT_TRUE(change_dir(root));
    TEST_ASSERT_TRUE(write_text("build.frey", BUILD_FILE));

    /* Command substitution in the URL. */
    expect_install_refused(
        "FROM std IMPORT deps\n"
        "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
        "\td.package(\"app\", version: \"0.1.0\")\n"
        "\tIMMUTABLE VALUE VARIABLE evil: deps::Dependency = d.git(\"evil\", \"$(touch pwned)\", branch: \"main\")\n"
        "\tRETURN d.manifest(ARRAY evil END)\n"
        "END FUNCTION manifest\n",
        "pwned");
    /* Backticks and a quote breakout in the URL. */
    expect_install_refused(
        "FROM std IMPORT deps\n"
        "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
        "\td.package(\"app\", version: \"0.1.0\")\n"
        "\tIMMUTABLE VALUE VARIABLE evil: deps::Dependency = d.git(\"evil\", \"x\\\"; touch pwned2; echo \\\"\", branch: \"main\")\n"
        "\tRETURN d.manifest(ARRAY evil END)\n"
        "END FUNCTION manifest\n",
        "pwned2");
    /* Git option injection through the URL. */
    expect_install_refused(
        "FROM std IMPORT deps\n"
        "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
        "\td.package(\"app\", version: \"0.1.0\")\n"
        "\tIMMUTABLE VALUE VARIABLE evil: deps::Dependency = d.git(\"evil\", \"--upload-pack=touch pwned3\", branch: \"main\")\n"
        "\tRETURN d.manifest(ARRAY evil END)\n"
        "END FUNCTION manifest\n",
        "pwned3");
    /* Command substitution in the rev. The URL is a local
       path that does not exist, so the clone fails before
       checkout either way; validation refuses the rev
       spelling itself. */
    expect_install_refused(
        "FROM std IMPORT deps\n"
        "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
        "\td.package(\"app\", version: \"0.1.0\")\n"
        "\tIMMUTABLE VALUE VARIABLE evil: deps::Dependency = d.git(\"evil\", \"./no-such-repo\", rev: \"$(touch pwned4)\")\n"
        "\tRETURN d.manifest(ARRAY evil END)\n"
        "END FUNCTION manifest\n",
        "pwned4");

    TEST_ASSERT_TRUE(change_dir(".."));
}
