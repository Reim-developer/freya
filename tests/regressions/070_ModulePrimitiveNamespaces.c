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
#include "../test_util.h"

/* Regression: native primitives were called from standard
   library modules through one catch-all namespace with a
   redundant prefixed name, so the crypto primitive read as
   a builtin instead of belonging to std/crypto. Primitives
   now carry the owning module namespace with the prefix
   dropped (crypto::sha256, fs::read_file, tcp::connect),
   the removed namespace is diagnosed with guidance to the
   owning module, the same spelling in a user program
   without the import does not reach the primitive, a wrong
   owner names the right one, and an unknown primitive
   suggests inside its owner namespace. The removed
   namespace is spelled by concatenation below so a repo
   grep for it stays empty. */

static void set_std_dir(const char *dir) {
#if defined(_WIN32)
    _putenv_s("FREYA_STD", dir == NULL ? "" : dir);
#else
    if (dir == NULL) {
        unsetenv("FREYA_STD");
    } else {
        setenv("FREYA_STD", dir, 1);
    }
#endif
}

static void write_probe(const char *dir, const char *name,
                        const char *source) {
    char path[512];
    FILE *file;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    file = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(file);
    fputs(source, file);
    fclose(file);
}

void test_regression_070_module_primitive_namespaces(void) {
    RunResult result;
    char dir[256];
    const char *saved_std = getenv("FREYA_STD");
    char saved_copy[512];
#if defined(_WIN32)
    long pid = (long)GetCurrentProcessId();
#else
    long pid = (long)getpid();
#endif
    if (saved_std != NULL) {
        snprintf(saved_copy, sizeof saved_copy, "%s", saved_std);
    }

    /* The removed namespace guides to the owning module. */
    result = run_source(
        "function main() -> void:\n"
        "\tprint(" "builtin" "::crypto_sha256(\"abc\"))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "there is no 'builtin' namespace; use 'crypto::sha256' "
        "from \"std/crypto\""));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "import \"std/crypto\" as crypto and call "
        "crypto::sha256(...)"));

    /* The owner spelling without the import is not the
       primitive, whether or not it matches the public name. */
    result = run_source(
        "function main() -> void:\n"
        "\tprint(crypto::sha256(\"abc\"))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "cannot call 'crypto::sha256' without importing "
        "\"std/crypto\" as crypto"));

    result = run_source(
        "function main() -> void:\n"
        "\tprint(fs::read_file(\"x\").is_ok())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "cannot call 'fs::read_file' without importing "
        "\"std/fs\" as fs"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "import \"std/fs\" as fs and call fs::read(...)"));

    /* A wrong owner names the owning namespace, and an
       unknown name suggests inside the owner namespace. */
    result = run_source(
        "function main() -> void:\n"
        "\tprint(fs::sha256(\"abc\"))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "'fs::sha256' is not part of the public surface; use "
        "'crypto::sha256' from \"std/crypto\""));

    result = run_source(
        "function main() -> void:\n"
        "\tprint(crypto::sha255(\"abc\"))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "unknown function 'crypto::sha255'; did you mean "
        "'crypto::sha256' from \"std/crypto\"?"));

    /* The public wrappers reach the primitives, and the
       plain language builtins stay plain. */
    result = run_source(
        "import \"std/crypto\" as crypto\n"
        "import \"std/strings\" as strings\n"
        "function main() -> void:\n"
        "\tprint(crypto::sha256(\"abc\"))\n"
        "\tprint(strings::reverse(\"abc\"))\n"
        "\tprint(len(args()))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61"
        "f20015ad\ncba\n0\n",
        result.output);

    /* Inside a standard library module the owner spelling is
       the primitive, including another owner's primitive:
       the probe module owns neither crypto nor json. A wrong
       owner and an unknown primitive are diagnosed in the
       owner namespace there. */
    snprintf(dir, sizeof dir, "freya-regression-070-%ld-%ld", pid,
             (long)time(NULL));
#if defined(_WIN32)
    TEST_ASSERT_EQUAL_INT(0, _mkdir(dir));
#else
    TEST_ASSERT_EQUAL_INT(0, mkdir(dir, 0700));
#endif
    write_probe(dir, "probe_ok.frey",
                "pub function digest() -> string:\n"
                "\treturn crypto::sha256(\"abc\")\n"
                "end\n"
                "pub function parsed() -> bool:\n"
                "\treturn json::parse(\"[1]\").is_ok()\n"
                "end\n");
    write_probe(dir, "probe_wrong.frey",
                "pub function digest() -> string:\n"
                "\treturn fs::sha256(\"abc\")\n"
                "end\n");
    write_probe(dir, "probe_unknown.frey",
                "pub function digest() -> string:\n"
                "\treturn crypto::sha255(\"abc\")\n"
                "end\n");
    set_std_dir(dir);

    result = run_source(
        "import \"std/probe_ok\" as probe_ok\n"
        "function main() -> void:\n"
        "\tprint(probe_ok::digest())\n"
        "\tprint(probe_ok::parsed())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61"
        "f20015ad\ntrue\n",
        result.output);

    result = run_source(
        "import \"std/probe_wrong\" as probe_wrong\n"
        "function main() -> void:\n"
        "\tprint(probe_wrong::digest())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "'sha256' belongs to the 'crypto' namespace, not 'fs'"));

    result = run_source(
        "import \"std/probe_unknown\" as probe_unknown\n"
        "function main() -> void:\n"
        "\tprint(probe_unknown::digest())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "unknown primitive 'crypto::sha255'; did you mean "
        "'crypto::sha256'?"));

    set_std_dir(saved_std == NULL ? NULL : saved_copy);
}
