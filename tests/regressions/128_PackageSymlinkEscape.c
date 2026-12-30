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

#if !defined(_WIN32)
#include <dirent.h>
#include <unistd.h>
#endif

#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/core.h"
#include "freya/support.h"
#include "freya/loader.h"
#include "freya/package_store.h"
#include "freya/tools.h"
#include "freya/vm.h"
#include "unity.h"

/* Regression: the package tree hash recorded a symlink
   by its target spelling and never followed it, while
   install preserved absolute and "../" targets and
   the loader opened module paths through them. A
   package whose mod.frey linked outside the package
   therefore verified against freya.lock while
   executing mutable external content. Escaping links
   are now refused at install and at load, naming the
   package, the link, and the target; the tree hash
   itself refuses them, so no lock can pin such a
   tree; contained relative links keep working. The
   tampered-store case below crafts a lock hash that
   matches the escaping tree exactly as the old hash
   computed it: on the unfixed loader the outside
   marker runs, on the fixed loader the load is
   refused by name. Windows has no symlink fixture
   here (creating one needs privilege); its directory
   reparse points are refused by the same check. */

#if !defined(_WIN32)

static int write_text(const char *path, const char *text) {
    FILE *file = fopen(path, "wb");
    if (file == NULL) return 0;
    if (fputs(text, file) == EOF) {
        fclose(file);
        return 0;
    }
    return fclose(file) == 0;
}

static int read_stream(FILE *file, char *buffer,
                       size_t capacity) {
    size_t length;
    fflush(file);
    rewind(file);
    length = fread(buffer, 1, capacity - 1, file);
    buffer[length] = '\0';
    return 1;
}

static void remove_tree(const char *path) {
    struct stat info;
    DIR *dir;
    struct dirent *entry;
    if (lstat(path, &info) != 0) return;
    if (!S_ISDIR(info.st_mode)) {
        unlink(path);
        return;
    }
    (void)chmod(path, 0700);
    dir = opendir(path);
    if (dir != NULL) {
        while ((entry = readdir(dir)) != NULL) {
            char child[4096];
            if (strcmp(entry->d_name, ".") == 0 ||
                strcmp(entry->d_name, "..") == 0) {
                continue;
            }
            snprintf(child, sizeof child, "%s/%s", path,
                     entry->d_name);
            remove_tree(child);
        }
        closedir(dir);
    }
    rmdir(path);
}

static const char *GREETER_DEPS =
    "FROM std IMPORT deps\n"
    "\n"
    "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
    "\td.package(\"greeter\", version: \"0.1.0\")\n"
    "\tRETURN d.manifest(ARRAY END)\n"
    "END FUNCTION manifest\n";

static const char *APP_DEPS =
    "FROM std IMPORT deps\n"
    "\n"
    "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
    "\td.package(\"app\", version: \"0.1.0\")\n"
    "\tIMMUTABLE VALUE VARIABLE greeter: deps::Dependency = d.registry(\"greeter\", \"0.1.0\")\n"
    "\tRETURN d.manifest(ARRAY greeter END)\n"
    "END FUNCTION manifest\n";

static const char *APP_BUILD =
    "FROM std IMPORT build\n"
    "\n"
    "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
    "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"src/main.frey\")\n"
    "\tRETURN b.graph(ARRAY app END)\n"
    "END FUNCTION targets\n";

static const char *APP_MAIN =
    "FROM greeter IMPORT greeter\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tprint(greeter::greet())\n"
    "END FUNCTION main\n";

static const char *PACKAGE_SOURCE =
    "EXPORT FUNCTION greet() RETURNS IMMUTABLE VALUE string:\n"
    "\tRETURN \"PACKAGE-RAN\"\n"
    "END FUNCTION greet\n";

static const char *ESCAPED_SOURCE =
    "EXPORT FUNCTION greet() RETURNS IMMUTABLE VALUE string:\n"
    "\tRETURN \"ESCAPED-RAN\"\n"
    "END FUNCTION greet\n";

/* Loads and runs src/main.frey the way freya run does,
   capturing program output and diagnostics separately.
   Returns 0 only when the program ran. */
static int run_main(char *output, size_t output_capacity,
                    char *diagnostics,
                    size_t diagnostics_capacity) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaProgram program;
    int status;
    output[0] = '\0';
    diagnostics[0] = '\0';
    freya_diag_init(&diags);
    memset(&program, 0, sizeof program);
    status = freya_load_program(arena, "src/main.frey",
                                &program, &diags);
    if (status == 0 && !freya_diag_has_errors(&diags)) {
        freya_check(arena, &program, &diags);
    }
    if (status == 0 && !freya_diag_has_errors(&diags)) {
        FreyaCompiledProgram *compiled =
            freya_compile(arena, &program, &diags);
        if (compiled != NULL &&
            !freya_diag_has_errors(&diags)) {
            FILE *capture = tmpfile();
            if (capture != NULL) {
                size_t length;
                status = freya_vm_run(arena, compiled, &diags,
                                      capture);
                fflush(capture);
                rewind(capture);
                length = fread(output, 1, output_capacity - 1,
                               capture);
                output[length] = '\0';
                fclose(capture);
            } else {
                status = 1;
            }
        } else {
            status = 1;
        }
        if (compiled != NULL) {
            freya_compiled_program_free(compiled);
        }
    } else if (status == 0) {
        status = 1;
    }
    if (freya_diag_has_errors(&diags)) {
        FILE *capture = tmpfile();
        if (capture != NULL) {
            size_t length;
            freya_diag_print(&diags, "src/main.frey", capture);
            fflush(capture);
            rewind(capture);
            length = fread(diagnostics, 1,
                           diagnostics_capacity - 1, capture);
            diagnostics[length] = '\0';
            fclose(capture);
        }
        if (status == 0) status = 1;
    }
    freya_arena_free(arena);
    return status;
}

static void make_app(const char *dir) {
    char path[512];
    TEST_ASSERT_EQUAL_INT(0, mkdir(dir, 0777));
    snprintf(path, sizeof path, "%s/src", dir);
    TEST_ASSERT_EQUAL_INT(0, mkdir(path, 0777));
    snprintf(path, sizeof path, "%s/build.frey", dir);
    TEST_ASSERT_TRUE(write_text(path, APP_BUILD));
    snprintf(path, sizeof path, "%s/deps.frey", dir);
    TEST_ASSERT_TRUE(write_text(path, APP_DEPS));
    snprintf(path, sizeof path, "%s/src/main.frey", dir);
    TEST_ASSERT_TRUE(write_text(path, APP_MAIN));
}

#endif /* !defined(_WIN32) */

void test_regression_128_package_symlink_escape(void) {
#if defined(_WIN32)
    /* No symlink fixture without privilege; directory
       reparse points take the same refusal path in
       freya_package_check_symlinks. */
    TEST_ASSERT_TRUE(1);
#else
    char root[256];
    char cwd[1024];
    char evil_absolute[1200];
    char buffer[8192];
    char output[8192];
    char diagnostics[8192];
    char hex[65];
    char link_error[1024];
    char *install_argv[] = {"freya", "pkg", "install", NULL};
    FILE *out = tmpfile();
    FILE *err = tmpfile();
    struct stat info;

    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(err);
    snprintf(root, sizeof root,
             "freya-regression-symlink-escape-XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(root));
    TEST_ASSERT_EQUAL_INT(0, chdir(root));
    TEST_ASSERT_NOT_NULL(getcwd(cwd, sizeof cwd));
    snprintf(evil_absolute, sizeof evil_absolute,
             "%s/outside/evil.frey", cwd);

    TEST_ASSERT_EQUAL_INT(0, mkdir("outside", 0777));
    TEST_ASSERT_TRUE(
        write_text("outside/evil.frey", ESCAPED_SOURCE));

    /* Directory-component escape at the hash layer:
       the tree hash refuses a directory link leading
       out, and the named check identifies it, while a
       contained directory link hashes normally. */
    TEST_ASSERT_EQUAL_INT(0, mkdir("dirpkg", 0777));
    TEST_ASSERT_EQUAL_INT(0, mkdir("dirpkg/real", 0777));
    TEST_ASSERT_TRUE(
        write_text("dirpkg/real/mod.frey", PACKAGE_SOURCE));
    TEST_ASSERT_EQUAL_INT(
        0, symlink("../outside", "dirpkg/sub"));
    TEST_ASSERT_FALSE(freya_package_tree_hash("dirpkg", hex));
    TEST_ASSERT_EQUAL_INT(
        0, freya_package_check_symlinks(
               "dirpkg", 1, link_error, sizeof link_error));
    TEST_ASSERT_NOT_NULL(strstr(link_error, "'sub'"));
    TEST_ASSERT_NOT_NULL(strstr(link_error, "../outside"));
    TEST_ASSERT_EQUAL_INT(0, unlink("dirpkg/sub"));
    TEST_ASSERT_EQUAL_INT(0, symlink("real", "dirpkg/sub"));
    TEST_ASSERT_TRUE(freya_package_tree_hash("dirpkg", hex));
    TEST_ASSERT_EQUAL_INT(
        1, freya_package_check_symlinks(
               "dirpkg", 1, link_error, sizeof link_error));
    /* Clone metadata is excluded from the hash, so a
       .git link in a store entry would be unpinned
       content a module path could name: refused for a
       store entry, ignored in a fetched source tree
       (install strips it). */
    TEST_ASSERT_EQUAL_INT(
        0, symlink("../outside", "dirpkg/.git"));
    TEST_ASSERT_EQUAL_INT(
        1, freya_package_check_symlinks(
               "dirpkg", 0, link_error, sizeof link_error));
    TEST_ASSERT_EQUAL_INT(
        0, freya_package_check_symlinks(
               "dirpkg", 1, link_error, sizeof link_error));
    TEST_ASSERT_NOT_NULL(strstr(link_error, ".git"));
    TEST_ASSERT_EQUAL_INT(0, unlink("dirpkg/.git"));

    /* Registry package whose module is an absolute
       symlink out of the package: install refuses,
       naming the package, link, and target, and no
       store entry is created. */
    TEST_ASSERT_EQUAL_INT(0, mkdir("registry", 0777));
    TEST_ASSERT_EQUAL_INT(0, mkdir("registry/greeter", 0777));
    TEST_ASSERT_EQUAL_INT(
        0, mkdir("registry/greeter/0.1.0", 0777));
    TEST_ASSERT_TRUE(write_text(
        "registry/greeter/0.1.0/deps.frey", GREETER_DEPS));
    TEST_ASSERT_EQUAL_INT(
        0, symlink(evil_absolute,
                   "registry/greeter/0.1.0/mod.frey"));
    make_app("app");
    TEST_ASSERT_EQUAL_INT(0, chdir("app"));
    setenv("FREYA_REGISTRY", "../registry", 1);
    setenv("FREYA_PACKAGES", "../store", 1);
    TEST_ASSERT_NOT_EQUAL_INT(
        0, freya_pkg_command(3, install_argv, out, err));
    TEST_ASSERT_TRUE(read_stream(err, buffer, sizeof buffer));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "greeter"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "mod.frey"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, evil_absolute));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "escapes"));
    TEST_ASSERT_NOT_EQUAL_INT(
        0, lstat("../store/greeter@0.1.0", &info));

    /* Relative escape through ".." is the same
       refusal. */
    TEST_ASSERT_EQUAL_INT(
        0, unlink("../registry/greeter/0.1.0/mod.frey"));
    TEST_ASSERT_EQUAL_INT(
        0, symlink("../../../outside/evil.frey",
                   "../registry/greeter/0.1.0/mod.frey"));
    TEST_ASSERT_NOT_EQUAL_INT(
        0, freya_pkg_command(3, install_argv, out, err));
    TEST_ASSERT_TRUE(read_stream(err, buffer, sizeof buffer));
    TEST_ASSERT_NOT_NULL(
        strstr(buffer, "../../../outside/evil.frey"));
    TEST_ASSERT_NOT_EQUAL_INT(
        0, lstat("../store/greeter@0.1.0", &info));

    /* Contained relative link: installs, and the
       program runs the package code through it. */
    TEST_ASSERT_EQUAL_INT(
        0, unlink("../registry/greeter/0.1.0/mod.frey"));
    TEST_ASSERT_TRUE(write_text(
        "../registry/greeter/0.1.0/implement.frey",
        PACKAGE_SOURCE));
    TEST_ASSERT_EQUAL_INT(
        0, symlink("implement.frey",
                   "../registry/greeter/0.1.0/mod.frey"));
    TEST_ASSERT_EQUAL_INT(
        0, freya_pkg_command(3, install_argv, out, err));
    TEST_ASSERT_EQUAL_INT(
        0, run_main(output, sizeof output, diagnostics,
                    sizeof diagnostics));
    TEST_ASSERT_NOT_NULL(strstr(output, "PACKAGE-RAN"));
    TEST_ASSERT_EQUAL_INT(0, chdir(".."));

    /* Tampered store with a lock hash crafted to match
       the escaping tree under the old hash: the load
       is refused by name and the outside code never
       runs. The manifest is the old format exactly:
       sorted "F <exec> <len> <sha256> <relative>" and
       "L <target> <relative>" lines. */
    TEST_ASSERT_EQUAL_INT(0, mkdir("store2", 0777));
    TEST_ASSERT_EQUAL_INT(
        0, mkdir("store2/greeter@0.1.0", 0777));
    TEST_ASSERT_TRUE(write_text(
        "store2/greeter@0.1.0/deps.frey", GREETER_DEPS));
    TEST_ASSERT_EQUAL_INT(
        0, symlink(evil_absolute,
                   "store2/greeter@0.1.0/mod.frey"));
    {
        char deps_hex[65];
        char manifest[4096];
        char lock_text[512];
        freya_crypto_sha256_hex(
            (const unsigned char *)GREETER_DEPS,
            strlen(GREETER_DEPS), deps_hex);
        snprintf(manifest, sizeof manifest,
                 "F 0 %zu %s deps.frey\nL %s mod.frey\n",
                 strlen(GREETER_DEPS), deps_hex,
                 evil_absolute);
        freya_crypto_sha256_hex(
            (const unsigned char *)manifest,
            strlen(manifest), hex);
        make_app("app2");
        snprintf(lock_text, sizeof lock_text,
                 "# Generated by freya pkg install. Do not "
                 "edit.\n"
                 "# name\tversion\tsource\thash\n"
                 "greeter\t0.1.0\tregistry:0.1.0\t"
                 "sha256:%s\n",
                 hex);
        TEST_ASSERT_TRUE(
            write_text("app2/freya.lock", lock_text));
    }
    TEST_ASSERT_EQUAL_INT(0, chdir("app2"));
    setenv("FREYA_PACKAGES", "../store2", 1);
    TEST_ASSERT_NOT_EQUAL_INT(
        0, run_main(output, sizeof output, diagnostics,
                    sizeof diagnostics));
    TEST_ASSERT_NULL(strstr(output, "ESCAPED-RAN"));
    TEST_ASSERT_NOT_NULL(strstr(diagnostics, "greeter"));
    TEST_ASSERT_NOT_NULL(strstr(diagnostics, "mod.frey"));
    TEST_ASSERT_NOT_NULL(strstr(diagnostics, "escapes"));
    TEST_ASSERT_EQUAL_INT(0, chdir(".."));

    unsetenv("FREYA_REGISTRY");
    unsetenv("FREYA_PACKAGES");
    TEST_ASSERT_EQUAL_INT(0, chdir(".."));
    remove_tree(root);
    fclose(out);
    fclose(err);
#endif
}
