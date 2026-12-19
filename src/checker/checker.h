#ifndef FREYA_CHECKER_H
#define FREYA_CHECKER_H

#include "core/core.h"
#include "parser/ast.h"

/* Type-checks the whole program. Returns 1 when the program is valid.
   Diagnostics are appended to diags. A program that fails checking must
   not be executed. */
int freya_check(FreyaArena *arena, FreyaProgram *program,
                FreyaDiagList *diags);

#endif
