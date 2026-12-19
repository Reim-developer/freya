#ifndef FREYA_VM_INTERNAL_H
#define FREYA_VM_INTERNAL_H

#include "vm/vm.h"

#include "core/checked.h"
#include "jit/jit.h"
#include "runtime/value.h"

#define FREYA_MAX_CALL_DEPTH 256

typedef struct {
    const FreyaCompiledFunction *function;
    size_t ip;
    size_t base;
    size_t writeback_slot;
    FreyaValue *writeback_value;
} FreyaVmFrame;

typedef struct {
    FreyaArena *arena;
    const FreyaCompiledProgram *program;
    FreyaDiagList *diags;
    FILE *out;
    FreyaValue *stack;
    size_t stack_count;
    size_t stack_capacity;
    FreyaVmFrame frames[FREYA_MAX_CALL_DEPTH];
    size_t frame_count;
    size_t call_depth;
    FreyaVmOptions options;
    FreyaVmStats *stats;
    size_t *call_counts;
    FreyaJitCode **jit_codes;
    uint8_t *jit_state;
    FreyaJitContext jit_ctx;
    FreyaValue result;
    int suspended; /* a YIELD stopped the current generator resume */
    FreyaValue yield_value; /* owned, valid while suspended */
    int failed;
    uint64_t rng_state;
    int exited;
    int exit_code;
} FreyaVm;

void *freya_vm_xrealloc(void *ptr, size_t size);
void freya_vm_ensure_stack(FreyaVm *vm, size_t extra);
/* Operand-stack push/pop are inline: they run per bytecode
   instruction. Growth is the slow path in vm.c. */
static inline void freya_vm_push(FreyaVm *vm, FreyaValue value) {
    if (vm->stack_count == vm->stack_capacity) {
        freya_vm_ensure_stack(vm, 1);
    }
    vm->stack[vm->stack_count++] = value;
}
static inline FreyaValue freya_vm_pop(FreyaVm *vm) {
    return vm->stack[--vm->stack_count];
}
void freya_vm_runtime_error(FreyaVm *vm, FreyaSpan span, const char *message);
uint16_t freya_vm_read_u16(const FreyaChunk *chunk, size_t *ip);
int freya_vm_string_compare(const FreyaValue *left, const FreyaValue *right);
int freya_vm_scalar_equal(const FreyaValue *left, const FreyaValue *right);
void freya_vm_execute(FreyaVm *vm, size_t stop_frame_count);
void freya_vm_maybe_compile(FreyaVm *vm, size_t index);
int64_t freya_vm_invoke_native(FreyaVm *vm, size_t index,
                               const int64_t *args);

/* Enters a function frame with owned args already on the stack.
   Captures are retained from the closure environment when non-NULL.
   Returns 0 on depth-limit failure. */
int freya_vm_enter_function(FreyaVm *vm, size_t index, size_t argc,
                            FreyaValue *closure_env,
                            size_t writeback_slot,
                            FreyaValue *writeback_value, FreyaSpan span);

/* Synchronous call used by core methods and iterator adapters.
   Takes ownership of args; result is owned. */
FreyaValue freya_vm_call_sync(FreyaVm *vm, size_t index, FreyaValue *args,
                              size_t argc, FreyaValue *closure_env,
                              FreyaValue *writeback_value, FreyaSpan span);
FreyaValue freya_vm_call_closure_sync(FreyaVm *vm, FreyaValue closure,
                                      FreyaValue *args, size_t argc,
                                      FreyaSpan span);

void freya_vm_call_builtin(FreyaVm *vm, FreyaBuiltin builtin, size_t argc,
                           FreyaSpan span);
void freya_vm_to_string(FreyaVm *vm, FreyaOpcode opcode);
void freya_vm_format_value(FreyaVm *vm, unsigned width,
                           unsigned precision_plus_one);
void freya_vm_build_collection(FreyaVm *vm, FreyaVmFrame *frame,
                               const FreyaChunk *chunk);
int freya_vm_collection_equal(const FreyaValue *left,
                              const FreyaValue *right);
int freya_vm_collection_contains(const FreyaValue *collection,
                                 const FreyaValue *key);
int freya_vm_collection_method(FreyaVm *vm, FreyaCoreMethod method,
                               FreyaValue receiver, FreyaValue *args,
                               size_t aux, FreyaSpan span,
                               FreyaValue *result_out);
FreyaValue freya_vm_collection_index(FreyaVm *vm, FreyaValue base,
                                     FreyaValue index, FreyaSpan span);
/* Map construction/iteration for JSON objects. Insert takes
   ownership of key and value; a duplicate key keeps its first
   position and takes the last value, as map literals do. Entries
   are borrowed interleaved key/value pairs in insertion order. */
FreyaValue freya_vm_map_new(void);
void freya_vm_map_insert_owned(FreyaValue *map, FreyaValue key,
                               FreyaValue value);
size_t freya_vm_map_count(const FreyaValue *map);
const FreyaValue *freya_vm_map_entries(const FreyaValue *map);
/* std.json_parse / std.json_stringify; see vm_json.c. Both take
   ownership of the argument and return an owned result. */
FreyaValue freya_vm_json_parse(FreyaVm *vm, size_t result_enum_index,
                               FreyaValue text);
FreyaValue freya_vm_json_stringify(FreyaVm *vm, FreyaValue value,
                                   FreyaSpan span);
void freya_vm_call_std(FreyaVm *vm, FreyaVmFrame *frame,
                       const FreyaChunk *chunk, FreyaSpan span);
void freya_vm_make_iterator(FreyaVm *vm, FreyaVmFrame *frame,
                            const FreyaChunk *chunk);
void freya_vm_iter_next_op(FreyaVm *vm, FreyaVmFrame *frame,
                           const FreyaChunk *chunk, FreyaSpan span);
void freya_vm_call_core_method(FreyaVm *vm, FreyaVmFrame *frame,
                               const FreyaChunk *chunk, FreyaSpan span);
void freya_vm_make_closure(FreyaVm *vm, FreyaVmFrame *frame,
                           const FreyaChunk *chunk);
void freya_vm_call_value(FreyaVm *vm, FreyaVmFrame *frame,
                         const FreyaChunk *chunk, FreyaSpan span);
/* Generator creation/resume; see vm_generator.c for the state layout.
   Make consumes argc owned args on top of the stack (plus retained
   captures from closure_env) and pushes the Iterator value. Next
   returns 1 with an owned element, 0 when exhausted or failed. */
void freya_vm_make_generator(FreyaVm *vm, size_t index, size_t argc,
                             FreyaValue *closure_env);
int freya_vm_generator_next(FreyaVm *vm, FreyaValue iterator,
                            FreyaSpan span, FreyaValue *out);

#endif
