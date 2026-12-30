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

/* Regression: checking an importer through the language
   server read imported modules from disk, so an unsaved
   signature edit in an open buffer was invisible to the
   importer's diagnostics -- the editor showed one program
   and the checker judged another. The loader therefore
   takes a source overlay (rust-analyzer's VFS layer): the
   callback supplies current in-memory text by normalized
   path for both existence probes and reads, and anything
   it does not claim falls through to disk. */

static char work_dir[256];
static char overlay_lib_path[512];
static char overlay_ghost_path[512];

static const char *overlay_read(void *context, const char *path,
                                size_t *length_out) {
    const char *text = NULL;
    (void)context;
    if (strcmp(path, overlay_lib_path) == 0) {
        /* The buffer renamed the export; disk still has add. */
        text = "PUBLIC FUNCTION add2(IMMUTABLE VALUE left: integer, IMMUTABLE VALUE right: integer) RETURNS IMMUTABLE VALUE integer:\n"
        	"\tRETURN left + right\n"
        	"END FUNCTION add2\n";
    } else if (strcmp(path, overlay_ghost_path) == 0) {
        /* A module that exists only as an unsaved buffer. */
        text = "PUBLIC FUNCTION answer() RETURNS IMMUTABLE VALUE integer:\n"
        	"\tRETURN 42\n"
        	"END FUNCTION answer\n";
    }
    if (text == NULL) {
        return NULL;
    }
    *length_out = strlen(text);
    return text;
}

static int load_and_check(const char *entry_name,
                          const char *entry_source,
                          const FreyaSourceOverlay *overlay) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaProgram program;
    char path[512];
    int status;
    snprintf(path, sizeof path, "%s/%s", work_dir, entry_name);
    freya_diag_init(&diags);
    status = freya_load_program_source_overlay(
        arena, path, entry_source, strlen(entry_source), overlay,
        &program, &diags);
    if (status == 0) {
        FreyaCheckOptions options;
        options.include_tests = 0;
        options.entry_tests_only = 0;
        options.require_main = 0;
        freya_check_with_options(arena, &program, &diags, options);
        status = freya_diag_has_errors(&diags) ? 1 : 0;
    }
    freya_arena_free(arena);
    return status;
}

void test_regression_080_loader_source_overlay(void) {
    long pid;
    FILE *file;
    char path[512];
    FreyaSourceOverlay overlay;
    const char *uses_add =
        "FROM lib IMPORT lib\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(lib::add(1, 2))\n"
        "END FUNCTION main\n";
    const char *uses_ghost =
        "FROM ghost IMPORT ghost\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(ghost::answer())\n"
        "END FUNCTION main\n";
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    snprintf(work_dir, sizeof work_dir,
             "freya-regression-080-%ld-%ld", pid,
             (long)time(NULL));
#if defined(_WIN32)
    TEST_ASSERT_EQUAL_INT(0, _mkdir(work_dir));
#else
    TEST_ASSERT_EQUAL_INT(0, mkdir(work_dir, 0700));
#endif
    snprintf(path, sizeof path, "%s/lib.frey", work_dir);
    file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(file);
    fputs("PUBLIC FUNCTION add(IMMUTABLE VALUE left: integer, IMMUTABLE VALUE right: integer) RETURNS IMMUTABLE VALUE integer:\n"
    	"\tRETURN left + right\n"
    	"END FUNCTION add\n",
          file);
    fclose(file);
    snprintf(path, sizeof path, "%s/build.frey", work_dir);
    file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(file);
    fputs("FROM std IMPORT build\n"
    	"\n"
    	"PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
    	"\tb.crate(\"lib\", root: \"lib.frey\")\n"
    	"\tb.crate(\"ghost\", root: \"ghost.frey\")\n"
    	"\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"main.frey\")\n"
    	"\tRETURN b.graph(ARRAY app END)\n"
    	"END FUNCTION targets\n",
          file);
    fclose(file);
    snprintf(overlay_lib_path, sizeof overlay_lib_path,
             "%s/lib.frey", work_dir);
    snprintf(overlay_ghost_path, sizeof overlay_ghost_path,
             "%s/ghost.frey", work_dir);
    overlay.read = overlay_read;
    overlay.context = NULL;

    /* Disk alone: add exists, ghost does not. */
    TEST_ASSERT_EQUAL_INT(
        0, load_and_check("main.frey", uses_add, NULL));
    TEST_ASSERT_EQUAL_INT(
        1, load_and_check("main.frey", uses_ghost, NULL));

    /* Overlay: the buffer's rename wins over disk, and the
       unsaved module resolves through the probe. */
    TEST_ASSERT_EQUAL_INT(
        1, load_and_check("main.frey", uses_add, &overlay));
    TEST_ASSERT_EQUAL_INT(
        0, load_and_check("main.frey", uses_ghost, &overlay));
}
