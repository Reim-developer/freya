# Baseline JIT

`freya run` compiles hot functions to native code with a baseline
method JIT on x86-64 and ARM64 under Linux, macOS, and Windows.
A function becomes hot after 32 calls; below that threshold it
runs on the bytecode VM and pays no JIT cost. Loops have two
more routes to native code. `main` is entered once, so its call
count never reaches the threshold, and a `main` containing a
loop compiles eagerly on entry instead of leaving its hot loop
on the VM; a `main` with no loop stays on the VM. Any other
function whose loop back edge is taken 32 times during a single
call tiers up mid-execution (on-stack replacement): the VM
compiles the function and transfers the live frame - locals and
operand stack - into native code at the loop head, so a hot
loop in a helper called once runs natively for the rest of the
call on both the scalar and general paths. The transferred
frame finishes natively; there is no deoptimization back to the
VM. Generator bodies tier up on pulls instead of back edges,
and a debugger session keeps frames on the VM so line events
fire as usual.
`freya run --no-jit <file.frey>` disables the JIT entirely. On
every other architecture or operating system every function stays
on the VM, with no behavior change; the VM is the portable
reference semantics on all of them. If executable memory cannot
be allocated for a function, that function also stays on the VM.

## Platform matrix

Both paths (scalar and general, below) compile on every cell:

| Operating system | x86-64 | ARM64 |
| --- | --- | --- |
| Linux | scalar + general | scalar + general |
| macOS | scalar + general | scalar + general |
| Windows | scalar + general | scalar + general |
| anything else | VM fallback | VM fallback |

The x86-64 emitters speak System V on Linux and macOS and the
Windows x64 convention (rcx/rdx entry, rcx/rdx/r8/r9 helper
arguments, fifth argument on the stack, 32-byte shadow space) on
Windows. The ARM64 emitters speak one register convention that
covers AAPCS64 on Linux and macOS and the Windows ARM64 ABI;
generated code never touches x18, which macOS and Windows
reserve. No runtime CPU feature checks are needed: the emitted
instruction subsets (SSE2 doubles on x86-64, base AArch64 with
FP64) are architectural baselines of both targets. The test
suite asserts on every supported cell that scalar and heap
programs actually compile (`jit_compiled` statistics), so a cell
cannot silently degrade to the VM.

Executable memory is W^X on every platform: mapped or allocated
writable, filled, then flipped to read-execute, never writable
and executable at the same time, with the instruction cache
flushed before first execution, and released when the run ends.
Windows uses `VirtualAlloc`/`VirtualProtect` plus
`FlushInstructionCache`; Linux and macOS x86-64 use
`mmap`/`mprotect`; macOS ARM64 uses a `MAP_JIT` mapping with the
per-thread write-protect toggle
(`pthread_jit_write_protect_np`) and `sys_icache_invalidate`,
falling back to plain `mmap`/`mprotect` if `MAP_JIT` is
unavailable.

Two platform notes are exact:

- Windows SEH: unwind information is registered for every
  generated function with `RtlAddFunctionTable` and deregistered
  when the code is freed, on both x86-64 and ARM64, for the
  scalar, general, and generator state-machine frames. The
  `.xdata` describes the exact prologue each emitter produces,
  so a structured exception or a C++ exception propagating
  through a generated frame (for example a fault inside a
  helper) unwinds it correctly, restoring the callee-saved
  registers and the stack pointer; the test suite verifies on
  Windows that `RtlLookupFunctionEntry` resolves generated code
  addresses and stops resolving them after the code is freed.
  Freya's own errors never unwind this way -- helpers return
  error codes and generated code exits through its epilogue --
  so this matters only for foreign exceptions and for stack
  walking by debuggers and profilers. One honest limit remains:
  a function whose native code exceeds the ARM64 `.xdata`
  function-length field (about 1 MiB of generated code) cannot
  be described, so it stays on the VM instead of running
  without unwind information.
- macOS hardened runtime: a process signed with the hardened
  runtime needs entitlements for executable memory:
  `com.apple.security.cs.allow-jit` for the `MAP_JIT` mapping
  on Apple Silicon, and
  `com.apple.security.cs.allow-unsigned-executable-memory` for
  the plain `mmap`/`mprotect` mapping on x86-64 and for the
  ARM64 fallback when `MAP_JIT` is unavailable. The fallback is
  explicit and still W^X: `MAP_JIT` first, then plain
  `mmap`/`mprotect`, then the VM. The entitlements file ships
  in the repository at `packaging/macos/freya.entitlements`,
  and the release workflow signs the macOS distribution binary
  with it under the hardened runtime and verifies the result.
  Without the entitlements the mappings fail and every function
  falls back to the VM with identical semantics. A binary that is
  not under the hardened runtime compiles and runs native code on
  both macOS cells.

## Two paths

A function compiles whole, or not at all; there is no partial
native execution and no deoptimization.

The scalar path compiles functions whose parameters and return
type are `integer`, `float`, `boolean`, or `void` and whose body stays
inside scalar bytecode (scalar constants, local load/store/release,
increment, pop, duplicate, typed integer/float arithmetic, bitwise and
shift operations, negation, logical not, typed integer/float/boolean
comparison, jumps including short-circuit forms, calls to
scalar-signature functions, the `print`, `assert`, `abs`, `min`,
`max`, `sqrt`, `floor`, and `ceil` builtins over operands whose
scalar kind eligibility proves by dataflow, and return). A `print`
of a string, character, or sized numeric value, an `assert` with a
message, and every other builtin keep the function on the general
path. A `REFERENCE` parameter or
return always declines the scalar path, even when the pointee is a
scalar: copying the value would lose the alias, so such a function
compiles on the general path instead. Native frames hold 8-byte
scalar slots and no heap references.

The general path compiles every other function, including generator
bodies, whatever its signature and body: strings and interpolation,
arrays, structures, tuples, enumerations including `Maybe`, `Result`, and `OTHERWISE ERROR`
propagation, maps and sets, closures and captured `MUTABLE VALUE VARIABLE`
cells, `REFERENCE` parameters, returns, locals, fields, and
pattern bindings, and `IDENTICAL TO` place identity, method
calls with `MUTABLE VALUE SELF` writeback, iterator adapters,
core methods, builtins, std calls
including JSON, sized numeric types (`i32`, `u32`, `u64`, `f32`),
`character`, ranges as values, slicing, membership, exponent, and
floor division. A closure that captures a reference compiles like
every other reference shape above: the captured slot holds the
reference cell itself, inside a capture cell when the binding is
mutable and can rebind, and loads, stores, and rebinding walk those
cells exactly as the VM handlers do, so mutation and rebinding are
visible through every alias. Default,
named, and variadic arguments compile to ordinary positional calls and do not
affect eligibility. Monomorphized generic instantiations compile like
any other function.

Generator bodies compile on the general path as native state
machines. Pulls count toward the compilation threshold, so a
generator that becomes hot mid-life resumes natively from exactly
the state the VM suspended. The resume entry dispatches on the
saved bytecode offset after the suspending `YIELD`; `YIELD`
itself calls a helper that records the yielded value and the
resume offset and exits through the native epilogue, leaving the
locals and operand stack owned in the heap frame buffer. While
suspended, those slots are the generator's saved stack in the
heap graph, so they are ordinary owned references and cycle
collector roots: dropping a suspended generator releases its
locals deterministically, and a cycle through its locals is
collected after the drop, exactly as on the VM. Pulling a
generator that is already running is the same runtime error in
both modes, and errors, `exit`, and the shared 256-call
depth limit behave identically. A pull recycles its execution
stack buffer, saved caller frames, defer buffer, and the
suspended stack shell, so a hot pull loop allocates none of
them per element; a nested pull takes its own buffers.
Eligibility rejects corrupt bytecode (bad operands, jump
targets that are not instruction boundaries, inconsistent operand
stack depths, paths that fall off the chunk) and frames beyond
the size limits (1024 parameters or captures, 4096 locals, 8192
locals plus operand slots); such functions stay on the VM.

## General-path execution model

The native frame holds `FreyaValue` locals and operand-stack
slots in a heap buffer. While the function runs, that buffer is
the VM value stack and the function has an ordinary VM frame at
base 0, so nested VM frames, shared opcode handlers, writeback,
and diagnostics all see exactly the values native code sees. The
buffer may move when a helper grows the stack; native code
reloads its base and top pointers after every helper call.

Simple operations are emitted natively: constant retain, local
load/store/release (including capture-cell and reference-cell
dereference, so a store through an alias updates the aliased place),
pop, duplicate, `integer`/`float`/`boolean` arithmetic and comparison with the same
overflow, division-by-zero, and shift checks as the VM, jumps,
range construction, and range parts. Sized-numeric operations
take the same native sequences when the operands are plain `integer`
or `float` and otherwise call the shared handler. Complex
opcodes call per-category runtime helpers with their operands
baked into the native code as immediates; the helpers run the
same decoded-operand handler functions the VM dispatch loop runs,
so JIT and VM semantics share one implementation and cannot
drift. No helper re-reads or re-dispatches bytecode.

Calls cross the boundary in both directions: native code calls
scalar, general, VM, closure, method, and generator callees, and
VM code, adapters, and core methods call native functions, under
one shared limit of 256 nested calls. Mutating-receiver and
`MUTABLE VALUE SELF` writeback moves the updated value back into the
caller's slot exactly as on the VM.

## Ownership and garbage collection

Every heap reference in a general native frame is an owned
reference-count reference, exactly as on the VM stack: loading a
local retains, storing transfers and releases the previous
contents, every instruction consumes its operands once, and
return and error exits release locals and operand temporaries.
Because owned references contribute to reference counts, they are
the roots the Bacon-Rajan cycle collector needs: trial deletion
preserves every cycle reachable from a native frame, including
mid-expression temporaries, with no native-frame scanning.
Acyclic objects still free deterministically at zero. Scalar
frames hold no heap references and need no roots by construction.

## Semantics

JIT execution is observably identical to VM execution: same
output, exit status, and runtime diagnostics with
`file:line:column`, including integer overflow, division and
modulo by zero, an out-of-range shift count, index and slice
bounds, assertion failures, `exit`, and the recursion limit.


## Optimization

Both emitters apply the same optimizations on x86-64 and ARM64;
there is no architecture asymmetry in what is optimized, only in
the instruction encodings.

Scalar path:

- A call to an already compiled scalar callee is a direct native
  call through a per-function entry table. The caller checks and
  accounts the shared 256-call depth limit and propagates a
  recorded error exactly as the call helper does, so recursion
  diagnostics are identical. Uncompiled, general-path, and VM
  callees still go through the helper, which counts calls toward
  the compilation threshold; once a callee is compiled, direct
  calls no longer increment its call count.
- The three hottest locals, by load/store/increment instruction
  count, live in callee-saved registers for the whole frame and
  never touch their memory slots.
- Peephole fusions: constant-operand integer arithmetic,
  division, shifts, and comparisons use immediates; comparisons
  followed by a conditional jump branch directly, including
  float NaN semantics; results store directly to a following
  local store or return; and a load-constant-update-store
  sequence on a hot local updates its register in place. A
  fusion consumes following instructions only when none of them
  is a jump target, and diagnostics keep the offset of the
  operation instruction.

General path:

- The same peephole fusions apply where the operand is a plain
  `integer`: constant-operand operations and comparisons operate on
  the stack-top payload, comparisons branch directly, and a
  load-constant-update-store sequence updates a plain `integer`
  local in place. Each fused sequence checks the operand kind
  at runtime and jumps to the unfused instruction when the check
  fails, so sized numerics and every other kind keep the shared
  helper semantics and diagnostics.
- A field or element read rooted at a local borrows the place
  through a `LOAD_PATH` walk and retains only the final value,
  emitted inline for a short field walk and a single index
  step. A one-step field or array element store is likewise
  inline: the root and index kinds and the bounds are checked
  in native code, a reference or capture cell in the final
  slot is written through unless the store is raw, and a heap
  old value releases through the store helper after the new
  value is in place. Any failed check, and every longer or
  mixed path, takes the shared handler with its exact
  diagnostic. A wider value binding moves out of its
  private hidden local through a native `TAKE_PATH` walk of
  field and payload steps, leaving the place void with
  no copy allocated; a capture or reference cell on the
  walk, an inline payload, or an index step takes the
  shared handler, which keeps the retained copy there.
  A `LOAD_REFERENCE_PATH` walk of field and payload steps
  to a place an earlier match already promoted is likewise
  native: cells on the way in dereference as the shared
  handler walks them, and the retained reference cell the
  destination already holds is pushed with no helper call.
  A destination not yet promoted, an inline payload, an
  index step, and a longer walk take the shared handler,
  so promotion itself keeps the one shared implementation.
  A pattern tag test is an `ENUM_TAG_PATH` walk of the same
  shape: the variant index is read from the borrowed
  destination slot in native code on both architectures,
  with no enumeration copy in the VM or the JIT, and a
  failed check or a longer walk takes the shared tag
  handler. A wider match scrutinee that is a plain local
  or a field path from one is borrowed in place when no
  arm has a guard and no pattern binds by `REFERENCE`, so
  a retained scrutinee is not copied into a hidden local
  per match; its bindings copy from the borrowed place.
  A guard proven to run no user code that could mutate
  the scrutinee borrows the place the same way, and a
  wider `IMMUTABLE VALUE` binding in such a stable arm
  that is only read through its fields aliases the
  place, so the guard and field reads are native
  `LOAD_PATH` walks with no binding copy at all. A
  wider `IMMUTABLE VALUE` variable reload whose
  remaining block passes the same stability proof
  aliases the place its initializer names the same
  way, so its field reads are native `LOAD_PATH` walks
  with no reload copy at all.
- Array indexing has a native fast path for an in-bounds `integer`
  index whose element is not a structure or tuple, when
  releasing the base array cannot free it and the array is
  already a buffered purple cycle-collector root. In that state
  the collector decrement hook would only possibly trigger a
  collection, so skipping it delays that trigger to a later
  decrement, allocation, or exit; it cannot change which objects
  are collected. Maps, strings, out-of-bounds indexes, and
  structure/tuple elements take the shared helper. An
  enumeration element whose payload is a single word copies
  inline and retains that payload in place, because the
  payload lives in the value itself; an enumeration with a
  wider payload takes the helper.
- Enumeration construction with a single-word payload (a
  scalar, a string, an array, a map, a function, or any
  other shared heap object), the tag and payload reads of
  such an enumeration, a borrowed payload read that ends a
  `LOAD_PATH` walk, and `value_or`, `is_some`, `is_none`,
  `is_success`, and `is_failure` on `Maybe` and `Result`
  values are emitted inline on x86-64 and ARM64: no payload
  slot is allocated and no helper is called. A wider
  payload (a structure, a tuple, a nested enumeration, or a
  range) keeps its owned slot - the value stays 32 bytes,
  so array elements and structure fields pay nothing for
  it - and `value_or` and the `is_some`, `is_none`,
  `is_success`, and `is_failure` tests on such a receiver
  call a specialized stack-top helper that transfers the
  winning payload or default out of the owned receiver
  instead of retaining a second copy, pools the payload
  slot, and releases the loser exactly once; generated
  code then drains any finalizer that release queued
  before the next instruction. A losing `value_or` value
  on the single-word path whose release would free it or
  run the cycle-collector hook, and a queued finalizer
  (the shared handler is the finalizer safepoint), take
  the shared handler with the operands intact, so
  identity, mutation through a reference binding, cycle
  collection, and diagnostics are unchanged. A reference
  pattern binding materializes a private payload slot
  before the first write, exactly where the old
  representation already had one.
- A structure construction that fuses a wider-payload
  enumeration field initializer into the field array
  tail (`BUILD_STRUCT_FUSED`) calls the specialized
  fused-build helper with the operand-stack top pointer
  directly on x86-64 and ARM64, so the payload slot
  costs no separate allocation and no enumeration build
  helper call; an inlined construction takes the shared
  build handler with the operands intact.
- Array `push` appends inline on x86-64 and ARM64 when the
  receiver is the uniquely owned local array with spare
  capacity, under the same copy-on-write uniqueness proof
  the VM handler makes; a shared receiver, a full array
  that must grow, or a queued finalizer takes the shared
  handler with the operands intact.
- Infallible operations that never grow the stack -- field
  load, enumeration tag and payload with a wider payload,
  `value_or` and the variant tests with a wider payload,
  array, tuple, and structure construction, enumeration
  construction with a wider payload, cell creation, and
  concatenation -- call specialized helpers with the
  operand-stack top pointer directly, without stack-count
  synchronization, span lookup, dispatch, or frame reload.
- Local loads copy before classifying the value kind, so scalar
  loads need one comparison, and scalar constants push
  directly. General frame buffers are recycled between calls,
  and scalar entries from the VM use a fixed argument buffer
  for up to 16 arguments.

Small callees are inlined into a caller at compile time on
both paths: the callee body is spliced into the caller chunk with
its locals remapped into an inline frame area, its constants
appended, and each return rewritten as a jump past the splice, so
both emitters share one transform. A leaf callee (no call-like
instruction of its own) splices as itself. On the general path a
callee whose calls are direct, method, closure, or dynamic calls
splices as its own inlined transform, so a closure calling a
captured closure inlines into its caller with the inner splice
inside it, level by level to a nesting bound; a call inside the
body that could not splice keeps the shared call path, entering
at the depth the spliced frame counts while its body runs, so
the recursion limit is unchanged. Splicing is bounded by callee
size, local count, and a total spliced-byte budget per caller. A general caller inlines scalar
and heap callees alike, including a `REFERENCE` parameter leaf,
whose alias names the same place as on the VM; the splice exit
releases every callee local, so no owned value lingers in the
inline area between calls. Semantics are unchanged: queued
finalizers drain and the recursion depth check still runs at the
call site, and an error inside an inlined body is reported in the
callee at the callee's own span. The one visible difference is
accounting: an inlined call does not increment the JIT call
counter, because no call happens. A generator or async body
never inlines, because its suspended slots keep the function's
own layout. Scalar code compiled for on-stack replacement is not
inlined into, because a live VM frame must transfer slot for
slot; general code inlines under both entries, with the resume
dispatch mapping each original loop head to its transformed
offset and the transfer zeroing the inline area below the
operand stack. A small leaf method call inlines into a general
caller the same way, with the receiver as argument zero; the
splice exit moves self back to the caller's writeback slot
with TAKE_LOCAL, writing through a capture or reference cell
there, before releasing the callee locals, exactly as a frame
return does; a self slot shared through a capture or
reference cell copies its pointee instead, so closures and
aliases sharing that place keep reading it. A
known small closure inlines the same way
into a general caller, behind a run-time guard on the closure
value itself. The candidate closure is named by provenance:
a closure created in the caller, one a direct callee
returns, resolved transitively through factory functions
of any depth and closures returning closures, one that
fills a parameter or capture slot at its call and creation
sites, or one read out of an array element, a structure
field, a tuple element, or a map entry the scan saw built
or mutated. A matching closure binds
its arguments and its retained captures - a captured
mutable cell, a captured
`REFERENCE` binding - into the inline area and runs the spliced
body, while any other closure value, including a rebound
variable, a replaced container element, and a generator or
async function, takes the shared
call path with the operand stack untouched. A parameter,
capture, or factory filled with up to eight different closures
names all eight candidates, spliced behind chained guards, so
no named filling takes the shared path. The candidates are
ordered by filling frequency, counted at compile time from
the filling sites in the program, with filling program order
breaking ties: the most frequent filling takes the first
guard, and past eight distinct fillings the eight most
frequent take the guards, so a ninth filling that fills its
slot at more sites than an earlier one splices instead of
guard-missing every guard, while a filling past the eight
named still guard-misses every guard into the shared path.
Frequency only orders and selects guards; the guards remain
the authority, so a mispredicted order costs guard misses,
never a wrong body. The guards run in that order, so a later
filling pays one guard check per earlier candidate, and every
spliced body counts against the same total spliced-byte
budget per caller, so eight
candidates at one site cannot grow the caller past the bound
one candidate already had. A guarded chain shares that budget
fairly with the other guarded sites of its caller: it takes
its share of the remaining budget divided by the guarded
sites from it on, unused share rolling forward, with a
reserve for the spliceable sites after it, so one wide chain
of large bodies cannot starve a later site of every splice;
a candidate past its site share keeps the shared path.
Capture mutation, aliasing, and rebinding are the frame's
own, because the inline capture slots hold the same retained
cell or reference the closure environment holds. A known small trait method
inlines the same way at a dynamic call, behind a guard on
the dynamic value's vtable slot: provenance names the
candidate method from the vtable that built the value,
through the same parameters, places, and returns. A
matching value binds its retained concrete self and its
arguments; a mutable self writes back into the dynamic
value at the splice exit, before the callee locals release,
so aliases observe the mutation exactly as on the shared
path, and any other dynamic value, including a different
concrete type and an iterator dynamic, takes the shared
call path with the operand stack untouched. A dynamic value
filled with concrete types likewise splices the eight most
frequent trait methods behind chained guards, most frequent
first. A mutable-self
candidate whose body is a narrow leaf borrows the concrete
value instead of retaining a copy: the guard proves the
concrete structure and that no sort comparator is running,
the concrete value moves into the inline self slot for the
body, and the exit moves it back, so no field array is
allocated or released per call. A heap field - a string or
an array-like object, up to four of them - is
snapshot-retained into an inline local after self on entry
and released in reverse field order at the exit, the
retain and release pair the copy and its writeback
performed, so a replaced heap field keeps its old value
alive until the exit and its finalizer and collector
buffering land where the shared path lands them; a plain
nested structure, tuple, or enumeration field whose only
heap leaves are strings needs no snapshot. The leaf proof
bars calls, captures, references, deferred cleanups in the
splice chain, a store through a heap field, and any
instruction that can fail after the first self mutation,
so an error exit restores the concrete value before
deferred cleanups run and aliases observe exactly the
shared-path state; every other candidate keeps the
retained copy and writeback. Heap slot releases on the general
path decrement string and array-like counts inline, skipping
the collector hook only for an already-buffered possible root
with no collection due, so collection timing is unchanged.

---

Previous: [Bytecode reference](bytecode.md) | Next: [Benchmarks](benchmarks.md)
