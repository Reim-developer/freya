# Intermediate representation

Freya compiles a program in four stages: the loader resolves
modules and macros, the checker assigns a type and a resolution
to every node, monomorphization replaces generic declarations
with concrete instantiations, and lowering produces the
intermediate representation (IR). The bytecode compiler and
the C++ code generator consume the IR and nothing else, so a
resolution rule exists in exactly one place and the two
backends cannot drift apart. The JIT executes bytecode, so it
inherits the same lowering.

The IR is a resolved tree, not a second syntax. Every
expression carries its checked type, every call carries its
resolved callee, and every enum variant and pattern carries
its variant index. Module qualifiers are gone: names are the
internal qualified names the loader produced, and the only
qualifier that remains is the owning module namespace on a
native primitive call, as in `crypto::sha256` inside
`std/crypto`. Macro invocations, imports, and `use` bindings
do not exist in the IR; they were expanded and resolved before
lowering.

## Invariants

A verifier checks the IR on every lowering, before a backend
consumes it:

- No macro node kinds, in any position.
- Every expression carries a non-NULL checked type, except a
  callee name node, which carries resolution instead of a
  value type.
- A module qualifier appears nowhere except the owning
  module namespace on a native primitive call.
- An enum variant node has its variant index set.
- A function has a body unless it is extern, host, or a trait
  method signature.
- Type nodes carry no macro invocation.

A violation is a compiler bug. It is reported as a diagnostic
at the node span, like any other compile error, instead of
reaching a backend.

## Inspecting the IR

```sh
freya disasm --ir hello.frey
```

This prints the exact IR both backends consume: struct and
enum declarations in program order, then each function as an
indented node tree with the checked type of every expression
and the resolved name of every call. The dump is deterministic:
two runs of one program print byte-identical text. It is a
reading aid, not a serialization format; there is no IR file
format and no way to feed IR back into the compiler.

---

Previous: [Native testing](testing.md) | Next: [Bytecode reference](bytecode.md)
