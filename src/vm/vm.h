#ifndef FREYA_VM_H
#define FREYA_VM_H

#include <stddef.h>
#include <stdio.h>

#include "core/core.h"
#include "vm/bytecode.h"

/* Baseline JIT: a function compiles to native code once its call
   count reaches the threshold. Cold programs pay no JIT cost. */
#define FREYA_JIT_DEFAULT_THRESHOLD 100

typedef struct {
    int jit_enabled;
    size_t jit_threshold;
    /* Arguments after the script path, for std.args(). May be NULL
       when the count is 0. */
    const char *const *program_args;
    size_t program_arg_count;
} FreyaVmOptions;

typedef struct {
    size_t jit_compiled; /* functions compiled to native code */
    size_t jit_calls;    /* native entries executed */
} FreyaVmStats;

/* Executes main() on the stack VM, with hot scalar functions
   running as baseline-JIT native code when enabled. Returns the
   process exit status: main's int result, 0 for void main, or 1
   on a runtime error (diagnostic appended to diags). Stats may be
   NULL. */
int freya_vm_run_with_options(FreyaArena *arena,
                              const FreyaCompiledProgram *program,
                              FreyaDiagList *diags, FILE *out,
                              FreyaVmOptions options,
                              FreyaVmStats *stats);
int freya_vm_run(FreyaArena *arena, const FreyaCompiledProgram *program,
                 FreyaDiagList *diags, FILE *out);

/* Runs one native test (setup, test body, teardown) in a fresh VM.
   Returns 0 when every phase passes, 1 on any failure; runtime
   diagnostics are appended to diags with file and line. Output
   goes to out, which the caller may capture per test. */
int freya_vm_run_test(FreyaArena *arena,
                      const FreyaCompiledProgram *program,
                      size_t test_index, FreyaDiagList *diags, FILE *out,
                      FreyaVmOptions options);

/* Writes a deterministic bytecode listing. */
void freya_disasm(const FreyaCompiledProgram *program, FILE *out);

#endif
