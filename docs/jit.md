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

## Supported subset

A function compiles whole, or not at all. It is eligible only when
all of the following hold:

- Parameters and return type are `int`, `float`, `bool`, or `void`.
  Sized numeric types (`i32`, `u32`, `u64`, `f32`) are not eligible
  and run on the VM
  (parameters are never `void`).
- Constants are `int`, `float`, or `bool` literals.
- The body uses only scalar bytecode: local load/store/release,
  increment, pop, duplicate, typed int/float arithmetic, bitwise
  and shift operations, negation, logical not, typed int/float/bool
  comparison, jumps including short-circuit forms, calls, and
  return. A half-open range literal loop is scalar bytecode.
- Every call targets a function with a scalar signature, including
  monomorphized generic instantiations.

Functions using strings (including interpolation), arrays, structs,
tuples, enums (including `?` propagation), ranges as values,
slicing, membership, exponent, floor division, method calls,
builtins, std calls, variadic parameters, closures or function
values, captured `var` cells, iterator adapters, core methods,
or generators (`YIELD` and any function returning `Iterator<T>`)
stay on the VM entirely. A scalar function called from a
generator body still compiles on its own. Default and named arguments compile to
ordinary positional scalar calls and do not affect eligibility. A
scalar function called from a closure still compiles on its own;
only the closure-containing function falls back, whole. There is no partial native execution and no
deoptimization. Calls cross the boundary in both directions: native
code calls VM functions through a helper, and VM code calls native
functions directly, under one shared limit of 256 nested calls.

## Semantics

JIT execution is observably identical to VM execution: same output,
exit status, and runtime diagnostics with `file:line:column`,
including integer overflow, division and modulo by zero, an
out-of-range shift count, and the recursion limit. Eligible frames hold only scalars, so native
frames contain no heap references and need no garbage-collection
roots; reference counting and cycle collection behave exactly as
on the VM.

Executable memory is mapped writable, filled, then flipped to
read-execute; it is never writable and executable at the same time,
and it is released when the run ends.
