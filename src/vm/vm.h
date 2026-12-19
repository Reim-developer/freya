#ifndef FREYA_VM_H
#define FREYA_VM_H

#include <stdio.h>

#include "core/core.h"
#include "vm/bytecode.h"

/* Executes main() on the stack VM. Returns the process exit status:
   main's int result, 0 for void main, or 1 on a runtime error
   (diagnostic appended to diags). */
int freya_vm_run(FreyaArena *arena, const FreyaCompiledProgram *program,
                 FreyaDiagList *diags, FILE *out);

/* Writes a deterministic bytecode listing. */
void freya_disasm(const FreyaCompiledProgram *program, FILE *out);

#endif
