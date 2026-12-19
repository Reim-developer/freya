#ifndef FREYA_INTERP_H
#define FREYA_INTERP_H

#include "core/core.h"
#include "parser/ast.h"

/* Runs main() of a type-checked program, writing program output to out.
   Returns the process exit status: main's int result, 0 for void main,
   or 1 on a runtime error (diagnostic appended to diags). */
int freya_run(FreyaArena *arena, FreyaProgram *program, FreyaDiagList *diags,
              FILE *out);

#endif
