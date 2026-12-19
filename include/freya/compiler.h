#ifndef FREYA_COMPILER_H
#define FREYA_COMPILER_H

#include "freya/core.h"
#include "freya/ast.h"
#include "freya/bytecode.h"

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
   declarations and names from the AST, so the arena must outlive it;
   free with freya_compiled_program_free. Compilation consumes the
   program (monomorphization rewrites it). */
FreyaCompiledProgram *freya_compile_with_options(
    FreyaArena *arena, FreyaProgram *program, FreyaDiagList *diags,
    FreyaCompileOptions options);
/* Ordinary program compilation: test blocks removed. */
FreyaCompiledProgram *freya_compile(FreyaArena *arena, FreyaProgram *program,
                                    FreyaDiagList *diags);

#endif
