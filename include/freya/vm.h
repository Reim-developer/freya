#ifndef FREYA_VM_H
#define FREYA_VM_H

#include <setjmp.h>
#include <stddef.h>
#include <stdio.h>

#include "freya/core.h"
#include "freya/bytecode.h"

/* Execution model: each OS thread owns an isolated heap.
   Reference counts are non-atomic and the cycle collector,
   pools, and runtime counters are thread-local (see
   freya/value.h and freya/gc.h), so concurrent VM runs on
   different threads are safe exactly when no FreyaValue crosses
   between them except through the channel deep-copy boundary.
   A single VM run must not re-enter itself from a callback on
   the same thread. Allocation failure inside a run is fatal to
   the process unless the embedding memory cap intercepts it;
   see the return-convention table in freya/core.h and
   Freya.h. */

/* Baseline JIT: a function compiles to native code once its call
   count reaches the threshold. Two loop cases reach native code
   without repeated calls. Main is entered once, so a main
   containing a loop (a backward jump) compiles eagerly on entry
   instead. Any other function whose loop back edge is taken the
   threshold number of times while one call is still running on
   the VM tiers up mid-execution (on-stack replacement): the VM
   compiles the function and transfers the live frame - locals
   and operand stack - into the native frame at the loop head, so
   a hot loop in a helper called once does not stay on the VM for
   the whole program. A main with no loop, and every cold
   function, stays on the VM and pays no JIT cost. */
#define FREYA_JIT_DEFAULT_THRESHOLD 32


/* JIT interface: the shared types generated code and the VM agree
   on, plus the function table the VM calls through. The VM
   library does not link the JIT library; the embedder supplies
   freya_jit_interface() (declared in freya/jit.h) in FreyaVmOptions
   to enable native compilation, or NULL to run the bytecode VM
   only. Semantics are identical either way. */
typedef enum {
    FREYA_JIT_OK = 0,
    FREYA_JIT_ERROR_OVERFLOW,
    FREYA_JIT_ERROR_DIVISION_BY_ZERO,
    FREYA_JIT_ERROR_MODULO_BY_ZERO,
    FREYA_JIT_ERROR_SHIFT,
    FREYA_JIT_ERROR_RECURSION_LIMIT,
    FREYA_JIT_ERROR_SQRT_NEGATIVE,
    FREYA_JIT_ERROR_ASSERTION,
    FREYA_JIT_ERROR_VM_FAILED /* diagnostic already recorded */
} FreyaJitError;

typedef enum {
    FREYA_JIT_NONE = 0,
    FREYA_JIT_SCALAR,
    FREYA_JIT_GENERAL
} FreyaJitKind;

/* Shared with generated code; field offsets are part of the
   emission contract: vm at 0, error_code at 8, error_function at
   12, error_offset at 16, depth_ptr at 24, scalar_entries at 32,
   jit_calls_ptr at 40, osr_offset at 48. Scalar generated code
   calls an already compiled scalar callee directly through
   scalar_entries (one FreyaJitEntry per function, NULL until
   compiled) after checking and accounting the shared call depth
   through depth_ptr, exactly as the call helper does; uncompiled
   callees still go through the helper, which counts calls and
   compiles hot functions. jit_calls_ptr, when non-NULL, counts
   native entries for the run statistics.

   osr_offset is the on-stack-replacement entry selector for the
   scalar path: 0 for an ordinary call, otherwise the bytecode
   offset of the loop head to enter at, plus one (so a loop head
   at offset 0 is representable). The VM sets it immediately
   before entering scalar code compiled for OSR, with the
   argument array holding every local slot followed by the
   operand-stack slots at the loop head; the generated prologue
   reads and clears it before any call, so a nested scalar call
   can never observe a stale selector. Invariant: osr_offset is
   0 whenever generated code is not in its prologue. */
typedef struct {
    void *vm;
    int error_code;
    int error_function;
    int error_offset;
    size_t *depth_ptr;
    void **scalar_entries;
    size_t *jit_calls_ptr;
    size_t osr_offset;
    size_t *finalizers_ptr;
    /* Collector possible-roots count and threshold at 64 and
       72: generated code's inline release decrements a heap
       count itself only when the object is already a buffered
       purple root and no collection is due, which is exactly
       when the collector decrement hook would do nothing. */
    size_t *gc_roots_ptr;
    size_t *gc_threshold_ptr;
    /* Head of the active sort-comparator guard list at 80, or
       NULL when no comparator sort is running: generated code
       that stores into a place inline falls back to the shared
       handler while a guard is active, so the handler can
       reject a comparator mutating the array being sorted. */
    void **sort_guard_ptr;
    /* The deferred-cleanup record stack at 88, 96, and 104,
       and the VM frame count at 112: generated code registers
       a proven-local cleanup by writing its record (captures
       inline, no closure allocation) straight into the record
       array when capacity remains, and discards the top
       record into a spliced cleanup body the same way. The
       pointers name the VM fields, so a suspended frame
       swapping the active record stack is observed exactly.
       A queued finalizer or a full record array takes the
       shared registration helper instead. */
    void **defers_ptr;
    size_t *defer_count_ptr;
    size_t *defer_capacity_ptr;
    size_t *frame_count_ptr;
} FreyaJitContext;

/* Captures a deferred-cleanup record holds inline instead of
   in a heap closure. A cleanup capturing more keeps the
   closure form; the record layout generated code writes is
   asserted where the JIT helpers meet the VM record type. */
#define FREYA_DEFER_INLINE_CAPTURES 4

typedef int64_t (*FreyaJitEntry)(FreyaJitContext *context,
                                 const int64_t *args);

/* General-path native frame, shared with generated code. Field
   offsets are part of the emission contract and asserted in
   general.c: slots 0, sp 8, count_ptr 88. slots is the locals plus
   operand-stack buffer (locals first, operand stack above them);
   sp is the operand-stack top pointer native code maintains and
   stores back on every exit; count_ptr points at the VM stack
   count native code synchronizes before helper calls. result is
   the owned return value once returned is set. */
typedef struct {
    FreyaValue *slots;
    FreyaValue *sp;
    size_t capacity;
    size_t locals;
    size_t function_index;
    FreyaValue *writeback_value;
    FreyaValue result;
    int returned;
    size_t *count_ptr;
    /* Generator state-machine fields (general path only).
       resume_offset is the bytecode offset native code dispatches
       to on entry: 0 for an ordinary call or a generator's first
       pull, the offset just after the YIELD that suspended a
       generator, or the loop-head offset of an on-stack
       replacement transfer. suspended and yield_value are set by the
       YIELD helper when a pull returns a value; the locals and
       operand slots below sp stay in the heap buffer and become
       the suspended generator's owned stack. Field offsets:
       resume_offset 96, suspended 104, yield_value 112. */
    size_t resume_offset;
    int suspended;
    FreyaValue yield_value;
    /* Helper attribution for a small callee inlined into this
       frame: generated code stores the callee function index
       plus one here before a helper call from the inlined body
       (0, the zero-initialized value, means the frame's own
       function), and the helper reads and clears it, so spans
       and chunk operands resolve in the callee exactly as a
       real frame would resolve them. Field offset 144. */
    size_t helper_function;
} FreyaJitFrame;

typedef int (*FreyaJitGeneralEntry)(FreyaJitContext *context,
                                    FreyaJitFrame *frame);

typedef struct FreyaJitCode FreyaJitCode;

typedef struct {
    FreyaJitCode *(*compile)(const FreyaCompiledProgram *program,
                             size_t function_index);
    /* Compiles code the VM may also enter mid-execution at a loop
       head (on-stack replacement). Scalar code compiled this way
       carries no inlining transform, so a live VM frame transfers
       slot for slot; general code may inline small callees, and
       its resume dispatch maps each original loop head to the
       transformed offset, with the inline locals area below the
       operand stack (see code_locals). May be NULL, in which case
       the VM never tiers a running frame up; ordinary call-count
       compilation is unaffected. */
    FreyaJitCode *(*compile_osr)(const FreyaCompiledProgram *program,
                                 size_t function_index);
    FreyaJitKind (*code_kind)(const FreyaJitCode *code);
    FreyaJitEntry (*code_entry)(const FreyaJitCode *code);
    FreyaJitGeneralEntry (*code_general_entry)(
        const FreyaJitCode *code);
    size_t (*code_max_stack)(const FreyaJitCode *code);
    void (*code_free)(FreyaJitCode *code);
    int64_t (*value_bits)(FreyaValue value);
    FreyaValue (*bits_value)(FreyaTypeKind kind, int64_t bits);
    /* Local slots the native frame expects below its operand
       stack. Equal to the function's max_locals unless small
       callees were inlined into the general path, whose locals
       live in an inline area after the function's own. May be
       NULL in an embedder table, meaning max_locals. */
    size_t (*code_locals)(const FreyaJitCode *code);
} FreyaJitInterface;

/* Debugger hook: invoked on the bytecode VM at every source-line
   change in the innermost frame (entering a function counts).
   locals borrows the frame's local slots, valid only during the
   call. debug_locals borrows the function's named-local ranges
   (see FreyaDebugLocal in freya/bytecode.h); the names in scope
   at ip are those whose [start_ip, end_ip) range covers it.
   Return 0 to continue execution, 1 to stop the program
   (the run then returns 0 with no diagnostic). The hook only
   fires for VM frames, so a debugger disables the JIT; with no
   hook set, execution pays one predictable branch per line
   change check. */
typedef struct {
    const char *function_name;
    const char *file;
    size_t line;
    size_t column;
    size_t depth; /* call depth, 1 for main */
    const FreyaValue *locals;
    size_t local_count;
    const FreyaDebugLocal *debug_locals;
    size_t debug_local_count;
    size_t ip; /* instruction offset within the function's chunk */
} FreyaDebugEvent;

typedef int (*FreyaDebugHook)(void *userdata,
                              const FreyaDebugEvent *event);

/* Capability gates for sandboxed embedding. The mask in
   FreyaVmOptions is explicit at every layer: 0 grants
   nothing, and a caller that wants the CLI surface names
   FREYA_CAP_ALL. There is no zero-means-all encoding. */
enum {
    FREYA_CAP_FILE = 1u << 0,   /* std file IO, async_read_file */
    FREYA_CAP_ENV = 1u << 1,    /* env, args */
    FREYA_CAP_EXIT = 1u << 2,   /* exit */
    FREYA_CAP_FFI = 1u << 3,    /* extern calls, ffi pointers */
    FREYA_CAP_THREAD = 1u << 4, /* thread_spawn */
    FREYA_CAP_STDIN = 1u << 5,  /* io.read_line */
    FREYA_CAP_NET = 1u << 6,    /* std/tcp, http(s)_get */
    FREYA_CAP_ALL = (1u << 7) - 1
};

/* Host function table for the embedding API. The callback
   receives borrowed argument values and writes an owned result;
   returning nonzero with a message in error makes the call a
   runtime error at the call site, never a process exit. */
typedef int (*FreyaNativeCallback)(void *userdata,
                                 const FreyaValue *args, size_t argc,
                                 FreyaValue *result, char *error,
                                 size_t error_capacity);
typedef struct {
    const char *name;
    FreyaNativeCallback callback;
    void *userdata;
} FreyaNativeFunction;

typedef struct {
    int jit_enabled;
    size_t jit_threshold;
    /* Arguments after the script path, for args(). May be NULL
       when the count is 0. */
    const char *const *program_args;
    size_t program_arg_count;
    /* Native compilation interface, or NULL for VM-only execution.
       jit_enabled has no effect without it. */
    const FreyaJitInterface *jit;
    /* Debugger hook and its userdata, or NULL. */
    FreyaDebugHook debug_hook;
    void *debug_userdata;
    /* Source for io.read_line(), or NULL for stdin. The REPL
       passes its session input, so a read_line in an input
       consumes the next line of that same stream. */
    FILE *input;
    /* Sandbox limits, 0 for unlimited. The instruction budget
       counts bytecode instructions; setting it disables the JIT
       for the run so native loops cannot bypass the count. The
       memory cap bounds accounted live heap bytes on this
       thread (see freya/value.h). */
    size_t instruction_budget;
    size_t memory_cap;
    unsigned capabilities; /* explicit mask; 0 grants nothing */
    const FreyaNativeFunction *native_functions;
    size_t native_function_count;
    /* Memory-cap recovery, for the embedding layer:
       freya_vm_call_function arms setjmp on this buffer when
       non-NULL, and a cap breach longjmps back into it, which
       unwinds and finishes the VM before returning 1 with a
       diagnostic and *memory_cap_exceeded set. Without it a
       cap breach is fatal like OOM. */
    jmp_buf *memory_cap_jump;
    int *memory_cap_exceeded;
} FreyaVmOptions;

typedef struct {
    size_t jit_compiled; /* functions compiled to native code */
    size_t jit_calls;    /* native entries executed */
    /* Entries into the general JIT path's shared opcode
       helpers. An operation the general emitters emit inline
       never enters a helper, so a hot loop over inline
       operations keeps this count constant in its trip
       count. */
    size_t jit_helper_calls;
    /* Collection core methods that took the generic dispatch
       in freya_vm_call_core_method - popped-argument copies,
       memory-cap root registration, and the sort-guard chain -
       because a sort comparator was running or a memory-cap
       recovery jump was armed. The map and set methods,
       hot and cold alike, dispatch straight off the operand
       stack and never count here, so a hot loop over them
       keeps this count constant in its trip count. */
    size_t collection_generic_dispatches;
    /* Polls of async channel send and receive primitives.
       Waiting senders and receivers sit in per-channel FIFO
       queues and only each queue head is rechecked, so this
       count grows linearly in the number of channel
       operations, never with the square of the waiter
       count. */
    size_t channel_primitive_polls;
    /* Serialized tree nodes allocated to carry channel
       values. A scalar, a string, a flat scalar array, and
       a channel or join handle cross as one inline or
       transit-block leaf and allocate none, however many
       transfers run; only a value graph (sharing, cycles,
       nested heap values) allocates nodes, one per value
       in the graph. Counted on the sending VM, so a send
       from a worker thread with no stats of its own is not
       counted here. */
    size_t channel_serial_nodes;
    /* Non-blocking reactor runs (UV_RUN_NOWAIT) the scheduler
       issued between turns. A turn with runnable work and no
       pending io runs none: channel readiness is rechecked
       synchronously and the async wake callback is a no-op,
       so this count stays constant over channel-only and
       spawn-only programs however many turns they take. */
    size_t reactor_nowait_runs;
    /* The most spawned tasks the scheduler retained at
       once. Done tasks are compacted out of the retained
       list as it fills, so sequential spawn-and-await keeps
       this bounded by the compaction threshold instead of
       growing with the total spawn count; tasks still
       pending stay retained as roots for the outermost
       block_on_task drop. */
    size_t spawned_tasks_retained_peak;
    /* The most async HTTPS transfers active on the
       reactor's libcurl multi handle at once. Concurrent
       transfers are bounded by sockets, never by the
       threadpool size, so this reaches the spawned
       transfer count however large it is. */
    size_t https_max_active_transfers;
    /* Work items queued on the libuv threadpool (async
       file work and async TCP name resolution). Async
       HTTPS never queues here. */
    size_t threadpool_work_queued;
    /* Whole-input scans json::parse runs over its text to
       classify a failure (UTF-8 validity, nesting depth).
       A successful parse runs none: yyjson validates the
       input as it parses, so the scans run only after a
       yyjson failure or a document nested past the cap,
       where they recover the exact byte offset and error
       precedence. This count stays at zero over any number
       of successful parses, however large the documents. */
    size_t json_input_scans;
    /* Buffer growths the JSON stringify writer performed.
       The buffer doubles, so one stringify grows it
       logarithmically in the output size, never per node:
       a 1000-object document stays in single digits. */
    size_t json_writer_growths;
} FreyaVmStats;

/* Executes main() on the stack VM, with hot scalar functions
   running as baseline-JIT native code when enabled. Returns the
   process exit status: main's integer result, 0 for void main, or 1
   on a runtime error (diagnostic appended to diags). Stats may be
   NULL. */
int freya_vm_run_with_options(FreyaArena *arena,
                              const FreyaCompiledProgram *program,
                              FreyaDiagList *diags, FILE *out,
                              FreyaVmOptions options,
                              FreyaVmStats *stats);
/* Convenience entry with default options and no JIT interface:
   bytecode VM only. Supply FreyaVmOptions with a JIT interface
   for native compilation. */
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

/* Runs one session chunk function (the REPL's per-input entry)
   in a fresh VM whose frame locals are the caller's persistent
   session locals. *locals holds *local_count owned values on
   entry, at most the function's max_locals, and ownership of
   the array transfers to the VM; on return *locals and
   *local_count hold the function's max_locals owned values
   after the run, on success and on failure alike, for the
   caller to keep, roll back, or release. The chunk function
   itself always runs on the bytecode VM; functions it calls
   follow the JIT options as usual. Returns 0 on success, 1 on a
   runtime error (diagnostic appended to diags), or the
   exit code. The function must not be a generator. */
int freya_vm_run_session_chunk(FreyaArena *arena,
                               const FreyaCompiledProgram *program,
                               size_t function_index,
                               FreyaDiagList *diags, FILE *out,
                               FreyaVmOptions options,
                               FreyaValue **locals,
                               size_t *local_count);

/* Writes a deterministic bytecode listing. */
/* Runs one compiled function by index with owned argument
   values (consumed) in a fresh VM on this thread. On success
   *result_out holds the owned result; on failure it is void and
   a diagnostic is appended. Returns 0 on success, 1 on a
   runtime error, or the exit code. Used by the embedding
   API and by thread entry points. */
int freya_vm_call_function(FreyaArena *arena,
                           const FreyaCompiledProgram *program,
                           FreyaDiagList *diags, FILE *out,
                           FreyaVmOptions options, size_t function_index,
                           FreyaValue *args, size_t argc,
                           FreyaValue *result_out);

void freya_disasm(const FreyaCompiledProgram *program, FILE *out);

/* Runs queued generator-drop finalizers and collects cycles
   for program until neither produces more, in a fresh VM.
   Used by the REPL when releasing session bindings outside a
   chunk run. Returns 0, 1 on a cleanup error (diagnostic
   appended), or the cleanup exit code; with suppress set,
   cleanup runs but its outcome is discarded. */
int freya_vm_drain_program_finalizers(
    FreyaArena *arena, const FreyaCompiledProgram *program,
    FreyaDiagList *diags, FILE *out, FreyaVmOptions options,
    int suppress);

/* Map construction and inspection for the embedding layer.
   Insert takes ownership of key and value. Entries are
   key/value pairs in insertion order. */
FreyaValue freya_vm_map_new(void);
FreyaValue freya_vm_set_new(void);
/* Presized for expected entries: no growth while inserting
   up to that many distinct keys or elements. */
FreyaValue freya_vm_map_new_sized(size_t expected);
FreyaValue freya_vm_set_new_sized(size_t expected);
void freya_vm_set_insert_owned(FreyaValue *set, FreyaValue element);
void freya_vm_map_insert_owned(FreyaValue *map, FreyaValue key,
                               FreyaValue value);
size_t freya_vm_map_count(const FreyaValue *map);
const FreyaValue *freya_vm_map_entries(const FreyaValue *map);

#endif
