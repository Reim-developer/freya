#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"
#include "checker/checker.h"
#include "core/core.h"
#include "module/loader.h"

/* Regression: module declarations were renamed to qualified names one
   module at a time while later modules still resolved references by
   original name, so diamond imports failed with "has no function".
   References must all be rewritten before any declaration is renamed. */
void test_regression_006_diamond_import_rename_order(void) {
    char pattern[] = "/tmp/freya-regression-006-XXXXXX";
    char path[512];
    FILE *file;
    FreyaArena *arena;
    FreyaDiagList diags;
    FreyaProgram program;
    int status;
    TEST_ASSERT_NOT_NULL(mkdtemp(pattern));

    snprintf(path, sizeof path, "%s/math.frey", pattern);
    file = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(file);
    fputs("pub function add(a: int, b: int) -> int:\n"
          "\treturn a + b\n"
          "end\n",
          file);
    fclose(file);

    snprintf(path, sizeof path, "%s/left.frey", pattern);
    file = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(file);
    fputs("import \"math.frey\" as math\n"
          "pub function left() -> int:\n"
          "\treturn math.add(1, 2)\n"
          "end\n",
          file);
    fclose(file);

    snprintf(path, sizeof path, "%s/main.frey", pattern);
    file = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(file);
    fputs("import \"math.frey\" as math\n"
          "import \"left.frey\" as left\n"
          "function main() -> void:\n"
          "\tprint(math.add(left.left(), 4))\n"
          "end\n",
          file);
    fclose(file);

    arena = freya_arena_new();
    freya_diag_init(&diags);
    status = freya_load_program(arena, path, &program, &diags);
    TEST_ASSERT_EQUAL_INT(0, status);
    freya_check(arena, &program, &diags);
    TEST_ASSERT_FALSE_MESSAGE(freya_diag_has_errors(&diags),
                              "diamond import produced diagnostics");
    freya_arena_free(arena);
}
