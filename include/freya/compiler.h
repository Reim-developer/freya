#ifndef FREYA_COMPILER_H
#define FREYA_COMPILER_H

#include "freya/core.h"
#include "freya/ast.h"
#include "freya/bytecode.h"
#include "freya/ir.h"

typedef struct {
    /* Compile test/setup/teardown blocks and record them in the
       compiled program's test list. When 0 they are removed before
       monomorphization, so test code cannot affect an ordinary
       program. Must match the checker's include_tests choice: a
       program checked without tests must compile without them. */
    int include_tests;
    /* With include_tests, compile only the entry module's test
       blocks; imported modules' tests belong to their own files. */
    int entry_tests_only;
} FreyaCompileOptions;

/* Compiles a type-checked program to bytecode. Returns NULL and
   appends diagnostics on failure. The result borrows struct
   declarations and names from the IR, so the arena must outlive it;
   free with freya_compiled_program_free. Compilation consumes the
   program (monomorphization rewrites it). */
FreyaCompiledProgram *freya_compile_with_options(
    FreyaArena *arena, FreyaProgram *program, FreyaDiagList *diags,
    FreyaCompileOptions options);
/* Lowers a type-checked program to verified IR: test blocks
   removed, monomorphization applied, AST lowered, invariants
   verified. Returns 0 and appends diagnostics on failure.
   Consumes the program. This is the exact IR the
   bytecode compiler consumes, exposed for the IR dump. */
int freya_lower_to_ir(FreyaArena *arena, FreyaProgram *program,
                      FreyaDiagList *diags, FreyaIrProgram *out);

/* Ordinary program compilation: test blocks removed. */
FreyaCompiledProgram *freya_compile(FreyaArena *arena, FreyaProgram *program,
                                    FreyaDiagList *diags);

#endif
