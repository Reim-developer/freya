#ifndef FREYA_CHECKER_H
#define FREYA_CHECKER_H

#include "freya/core.h"
#include "freya/ast.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* Check test/setup/teardown bodies. When 0 they are ignored
       entirely, so a broken test never breaks freya run. */
    int include_tests;
    /* With include_tests, check only the entry module's test
       blocks; imported modules' tests belong to their own files. */
    int entry_tests_only;
    /* Require an entry main. freya test clears this: a test file
       needs no main, and main is never run there. */
    int require_main;
} FreyaCheckOptions;

/* Type-checks the whole program. Returns 1 when the program is valid.
   Diagnostics are appended to diags. A program that fails checking must
   not be executed. */
int freya_check_with_options(FreyaArena *arena, FreyaProgram *program,
                             FreyaDiagList *diags,
                             FreyaCheckOptions options);
/* Ordinary program checking: test blocks ignored, main required. */
int freya_check(FreyaArena *arena, FreyaProgram *program,
                FreyaDiagList *diags);

#ifdef __cplusplus
}
#endif

#endif
