#ifndef FREYA_COMPILER_H
#define FREYA_COMPILER_H

#include "core/core.h"
#include "parser/ast.h"
#include "vm/bytecode.h"

/* Compiles a type-checked program to bytecode. Returns NULL and
   appends diagnostics on failure. The result borrows struct
   declarations and names from the AST, so the arena must outlive it;
   free with freya_compiled_program_free. */
FreyaCompiledProgram *freya_compile(FreyaArena *arena, FreyaProgram *program,
                                    FreyaDiagList *diags);

#endif
