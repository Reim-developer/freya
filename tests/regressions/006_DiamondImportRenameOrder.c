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

/* Regression: module declarations were renamed to qualified names one
   module at a time while later modules still resolved references by
   original name, so diamond imports failed with "has no function".
   References must all be rewritten before any declaration is renamed. */
void test_regression_006_diamond_import_rename_order(void) {
    /* Unique-enough directory under the working directory, as in
       test_modules: mkdtemp is not declared under strict C11 on
       macOS and does not exist on Windows. */
    char pattern[256];
    char path[512];
    FILE *file;
    FreyaArena *arena;
    FreyaDiagList diags;
    FreyaProgram program;
    int status;
#if defined(_WIN32)
    long pid = (long)GetCurrentProcessId();
#else
    long pid = (long)getpid();
#endif
    snprintf(pattern, sizeof pattern,
             "freya-regression-006-%ld-%ld", pid, (long)time(NULL));
#if defined(_WIN32)
    TEST_ASSERT_EQUAL_INT(0, _mkdir(pattern));
#else
    TEST_ASSERT_EQUAL_INT(0, mkdir(pattern, 0700));
#endif

    snprintf(path, sizeof path, "%s/math.frey", pattern);
    file = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(file);
    fputs("PUBLIC FUNCTION add(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer:\n"
    	"\tRETURN a + b\n"
    	"END FUNCTION add\n",
          file);
    fclose(file);

    snprintf(path, sizeof path, "%s/left.frey", pattern);
    file = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(file);
    fputs("FROM math IMPORT math\n"
    	"PUBLIC FUNCTION left() RETURNS IMMUTABLE VALUE integer:\n"
    	"\tRETURN math::add(1, 2)\n"
    	"END FUNCTION left\n",
          file);
    fclose(file);

    snprintf(path, sizeof path, "%s/main.frey", pattern);
    file = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(file);
    fputs("FROM math IMPORT math\n"
    	"FROM left IMPORT left\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(math::add(left::left(), 4))\n"
    	"END FUNCTION main\n",
          file);
    fclose(file);

    snprintf(path, sizeof path, "%s/build.frey", pattern);
    file = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(file);
    fputs("FROM std IMPORT build\n"
    	"\n"
    	"PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
    	"\tb.crate(\"math\", root: \"math.frey\")\n"
    	"\tb.crate(\"left\", root: \"left.frey\")\n"
    	"\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"main.frey\")\n"
    	"\tRETURN b.graph(ARRAY app END)\n"
    	"END FUNCTION targets\n",
          file);
    fclose(file);
    snprintf(path, sizeof path, "%s/main.frey", pattern);

    arena = freya_arena_new();
    freya_diag_init(&diags);
    status = freya_load_program(arena, path, &program, &diags);
    TEST_ASSERT_EQUAL_INT(0, status);
    freya_check(arena, &program, &diags);
    TEST_ASSERT_FALSE_MESSAGE(freya_diag_has_errors(&diags),
                              "diamond import produced diagnostics");
    freya_arena_free(arena);
}
