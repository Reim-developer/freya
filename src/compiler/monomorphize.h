#ifndef FREYA_MONOMORPHIZE_H
#define FREYA_MONOMORPHIZE_H

#include "freya/core.h"
#include "freya/ast.h"

/* Expands generic instantiations in a type-checked program by
   monomorphization: each concrete instantiation of a generic
   function or struct becomes its own declaration with a mangled
   name such as identity<integer> or Box<Box<integer>>, deduplicated across
   call sites. Generic declarations are removed. Returns 1 on
   success; on failure diagnostics are appended. Instantiation is
   bounded: at most 512 instantiations and type nesting depth 32,
   so recursive generic expansion is an error, never a hang. */
int freya_monomorphize(FreyaArena *arena, FreyaProgram *program,
                       FreyaDiagList *diags);

#endif
