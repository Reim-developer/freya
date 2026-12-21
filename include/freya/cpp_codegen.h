#ifndef FREYA_CPP_CODEGEN_H
#define FREYA_CPP_CODEGEN_H

#include "freya/core.h"
#include "freya/ast.h"

/* Generates a self-contained C++20 translation unit from a
   type-checked program. The runtime template headers (runtime/
   cpp/ in the repository) the program needs are embedded into
   the output in dependency order, so the generated file
   compiles with a system C++20 compiler and no Freya library
   unless the program reaches the networking or cryptography
   primitives, which link the support library. Generation consumes the program
   (monomorphization rewrites it), exactly like bytecode
   compilation. Returns a malloc-owned source string on success;
   on failure returns NULL and appends diagnostics naming each
   unsupported construct. entry_path names the entry module in
   the generated file header. */
char *freya_generate_cpp(FreyaArena *arena, FreyaProgram *program,
                         const char *entry_path, FreyaDiagList *diags);

#endif
