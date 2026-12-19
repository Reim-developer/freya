# freya baseline JIT

On x86-64 Linux, `freya run` compiles hot functions to native code
with a baseline method JIT. A function becomes hot after 100 calls;
below that threshold it runs on the bytecode VM and pays no JIT
cost. `freya run --no-jit <file.frey>` disables the JIT entirely.
On other platforms and architectures every function stays on the
VM, with no behavior change. That includes Windows and macOS on
x86-64 (the native code uses the System V calling convention and
POSIX executable-memory mapping; Windows would need a different
calling convention plus VirtualAlloc/VirtualProtect, and macOS
hardened-runtime processes need the allow-jit entitlement for
executable memory) and every ARM64 target, where no code
generator exists yet. The VM is the portable reference semantics
on all of them.

## Two paths

A function compiles whole, or not at all; there is no partial
native execution and no deoptimization.

The scalar path compiles functions whose parameters and return
type are `int`, `float`, `bool`, or `void` and whose body stays
inside scalar bytecode (scalar constants, local load/store/release,
increment, pop, duplicate, typed int/float arithmetic, bitwise and
shift operations, negation, logical not, typed int/float/bool
comparison, jumps including short-circuit forms, calls to
scalar-signature functions, and return). Native frames hold 8-byte
scalar slots and no heap references.

The general path compiles every other function, whatever its
signature and body: strings and interpolation, arrays, structs,
tuples, enums including `Option`, `Result`, and `?` propagation,
maps and sets, closures and captured `var` cells, method calls
with `var self` writeback, iterator adapters, core methods,
builtins, std calls including JSON, sized numeric types (`i32`,
`u32`, `u64`, `f32`), `char`, ranges as values, slicing,
membership, exponent, and floor division. Default, named, and
variadic arguments compile to ordinary positional calls and do not
affect eligibility. Monomorphized generic instantiations compile
like any other function.

The one ineligible form is a generator body. `YIELD` suspends a
frame and a later pull resumes it, which a native frame cannot
do, so generator functions stay on the VM. Scalar and heap
functions a generator calls still compile on their own, and
pulling a generator from native code (directly or through an
adapter) keeps the shared call-depth limit and ownership rules.
Eligibility also rejects corrupt bytecode (bad operands, jump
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
load/store/release (including cell dereference), pop, duplicate,
`int`/`float`/`bool` arithmetic and comparison with the same
overflow, division-by-zero, and shift checks as the VM, jumps,
range construction, and range parts. Sized-numeric operations
take the same native sequences when the operands are plain `int`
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
`var self` writeback copy the updated value back into the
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
bounds, assertion failures, `std.exit`, and the recursion limit.

Executable memory is mapped writable, filled, then flipped to
read-execute; it is never writable and executable at the same
time, and it is released when the run ends.
