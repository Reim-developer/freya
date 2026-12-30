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
#include "freya/checker.h"
#include "freya/core.h"
#include "freya/loader.h"
#include "../test_util.h"

/* Regression: a module declaration names its files as a
   list, and several files form one module. Declarations
   merge across the files, private names are module-private
   across them and rejected from other modules, and a name
   defined in two files is an error naming both. One file
   belongs to one module, and an empty files list declares
   nothing. */

static char work_dir[256];

typedef struct {
    int status;
    char diagnostics[4096];
} LoadResult;

static LoadResult load_main(const char *source) {
    LoadResult result;
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaProgram program;
    char path[512];
    size_t i;
    size_t used = 0;
    memset(&result, 0, sizeof result);
    test_write_file_in(work_dir, "src/main.frey", source);
    snprintf(path, sizeof path, "%s/src/main.frey", work_dir);
    freya_diag_init(&diags);
    result.status =
        freya_load_program(arena, path, &program, &diags);
    if (result.status == 0) {
        freya_check(arena, &program, &diags);
        result.status = freya_diag_has_errors(&diags) ? 1 : 0;
    }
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

static void expect_ok(const char *source) {
    LoadResult result = load_main(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
}

static void expect_load_error(const char *source, const char *needle) {
    LoadResult result = load_main(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle),
        result.diagnostics);
}

static void write_build(const char *tree) {
    char text[2048];
    snprintf(text, sizeof text,
             "FROM std IMPORT build\n"
             "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
             "%s\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"src/main.frey\")\n"
             "\tRETURN b.graph(ARRAY app END)\n"
             "END FUNCTION targets\n",
             tree);
    test_write_file_in(work_dir, "build.frey", text);
}

void test_regression_110_multi_file_modules(void) {
    long pid;
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    snprintf(work_dir, sizeof work_dir,
             "freya-regression-110-%ld-%ld", pid,
             (long)time(NULL));
#if defined(_WIN32)
    TEST_ASSERT_EQUAL_INT(0, _mkdir(work_dir));
#else
    TEST_ASSERT_EQUAL_INT(0, mkdir(work_dir, 0700));
#endif
    test_make_dir_in(work_dir, "src");
    test_make_dir_in(work_dir, "lib");
    test_make_dir_in(work_dir, "lib/core");
    test_make_dir_in(work_dir, "lib/core/net");
    write_build(
        "\tb.crate(\"core\", root: \"lib/core.frey\")\n"
        "\tb.public_module(\"core::net\", files: "
        "ARRAY \"lib/core/net/tcp.frey\", "
        "\"lib/core/net/http.frey\" END)\n");
    test_write_file_in(work_dir, "lib/core.frey",
               "PUBLIC IMMUTABLE VALUE CONSTANT ANSWER: integer = 42\n");
    test_write_file_in(work_dir, "lib/core/net/tcp.frey",
               "PRIVATE FUNCTION base() RETURNS IMMUTABLE VALUE integer:\n"
               "\tRETURN 200\n"
               "END FUNCTION base\n"
               "PUBLIC FUNCTION tcp_status() RETURNS IMMUTABLE VALUE integer:\n"
               "\tRETURN base()\n"
               "END FUNCTION tcp_status\n");
    test_write_file_in(work_dir, "lib/core/net/http.frey",
               "PUBLIC FUNCTION status() RETURNS IMMUTABLE VALUE integer:\n"
               "\tRETURN base() + tcp_status() - 199\n"
               "END FUNCTION status\n");

    /* Cross-file calls, public and private, inside one
       module: http.frey calls the private base and the
       public tcp_status declared in tcp.frey. */
    expect_ok("FROM core IMPORT net\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(net::status() + net::tcp_status())\n"
    	"END FUNCTION main\n");

    /* The same import written in both files binds once. */
    test_write_file_in(work_dir, "lib/core/net/http.frey",
               "FROM std IMPORT strings\n"
               "PUBLIC FUNCTION status() RETURNS IMMUTABLE VALUE integer:\n"
               "\tRETURN base() + len(strings::capitalize(\"x\"))\n"
               "END FUNCTION status\n");
    test_write_file_in(work_dir, "lib/core/net/tcp.frey",
               "FROM std IMPORT strings\n"
               "PRIVATE FUNCTION base() RETURNS IMMUTABLE VALUE integer:\n"
               "\tRETURN 200 + len(strings::capitalize(\"y\")) - 1\n"
               "END FUNCTION base\n"
               "PUBLIC FUNCTION tcp_status() RETURNS IMMUTABLE VALUE integer:\n"
               "\tRETURN base()\n"
               "END FUNCTION tcp_status\n");
    expect_ok("FROM core IMPORT net\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(net::status())\n"
    	"END FUNCTION main\n");

    /* Private is module-private: another module naming the
       private declaration is rejected. */
    expect_load_error("FROM core IMPORT net\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(net::base())\n"
    	"END FUNCTION main\n",
                 "is private in module");

    /* A public name defined in two files of one module is
       an error naming both files. */
    test_write_file_in(work_dir, "lib/core/net/http.frey",
               "PUBLIC FUNCTION tcp_status() RETURNS IMMUTABLE VALUE integer:\n"
               "\tRETURN 500\n"
               "END FUNCTION tcp_status\n");
    expect_load_error("FROM core IMPORT net\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(net::tcp_status())\n"
    	"END FUNCTION main\n",
                 "function 'tcp_status' is defined in both");
    {
        LoadResult result = load_main(
            "FROM core IMPORT net\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(net::tcp_status())\n"
            "END FUNCTION main\n");
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "tcp.frey"),
            result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "http.frey"),
            result.diagnostics);
    }

    /* A private name defined in two files is the same
       error. */
    test_write_file_in(work_dir, "lib/core/net/http.frey",
               "PRIVATE FUNCTION base() RETURNS IMMUTABLE VALUE integer:\n"
               "\tRETURN 500\n"
               "END FUNCTION base\n"
               "PUBLIC FUNCTION status() RETURNS IMMUTABLE VALUE integer:\n"
               "\tRETURN base()\n"
               "END FUNCTION status\n");
    expect_load_error("FROM core IMPORT net\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(net::status())\n"
    	"END FUNCTION main\n",
                 "function 'base' is defined in both");

    /* One file belongs to one module. */
    test_write_file_in(work_dir, "lib/core/net/http.frey",
               "PUBLIC FUNCTION status() RETURNS IMMUTABLE VALUE integer:\n"
               "\tRETURN base()\n"
               "END FUNCTION status\n");
    write_build(
        "\tb.crate(\"core\", root: \"lib/core.frey\")\n"
        "\tb.public_module(\"core::net\", files: "
        "ARRAY \"lib/core/net/tcp.frey\", "
        "\"lib/core/net/http.frey\" END)\n"
        "\tb.module(\"core::again\", files: "
        "ARRAY \"lib/core/net/http.frey\" END)\n");
    expect_load_error("FROM core IMPORT net\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(net::status())\n"
    	"END FUNCTION main\n",
                 "one file belongs to one module");

    /* An empty files list declares nothing. */
    write_build(
        "\tb.crate(\"core\", root: \"lib/core.frey\")\n"
        "\tb.public_module(\"core::net\", files: ARRAY END)\n");
    expect_load_error("FROM core IMPORT net\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1)\n"
    	"END FUNCTION main\n",
                 "declares no files");
}
