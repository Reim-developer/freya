# Freya documentation

<p align="center">
  <img src="images/freya.png" alt="Freya: a pink hippopotamus" width="200">
</p>

## Guide

- [Getting started](guide/getting-started.md) - installation,
  a first program, errors, and projects.
- [Values and control flow](guide/values-and-control-flow.md) -
  scalars, strings, arrays, conditionals, and loops.
- [Functions and closures](guide/functions-and-closures.md) -
  parameters, function values, and capture rules.
- [Structures, enumerations, and pattern matching](guide/data-types.md) -
  data types, methods, tuples, match, maps, and sets.
- [Generics and traits](guide/generics-and-traits.md) - explicit
  type arguments, bounds, and operator traits.
- [Iterators and generators](guide/iterators-and-generators.md) -
  the iterator protocol, lazy adapters, and `YIELD`.
- [Errors and testing](guide/errors-and-testing.md) - `Maybe`,
  `Result`, propagation with `OTHERWISE ERROR`, assertions, and native tests.
- [Modules and the standard library](guide/modules-and-stdlib.md) -
  imports, visibility, re-export, and the two library layers.

## Language reference

- [Lexical structure](reference/lexical.md) - source text,
  identifiers, literals, and interpolation.
- [Types](reference/types.md) - numeric and text types, composite
  types, equality, and comparison.
- [Expressions](reference/expressions.md) - grammar, precedence,
  operator semantics, indexing, and propagation.
- [Statements](reference/statements.md) - bindings, `BIND` statements,
  loops, match statements, return, and yield.
- [Declarations](reference/declarations.md) - program structure,
  functions, structures, enumerations, implement blocks, and patterns.
- [Generics](reference/generics.md) - explicit type arguments,
  checking, monomorphization, and limits.
- [Traits](reference/traits.md) - declaring and implementing
  traits, supertraits, trait objects, and the iterator protocol.
- [Classes](reference/classes.md) - class sugar over structure and
  implement: visibility, constructors, static methods, and properties.
- [Modules](reference/modules.md) - import rules, use, and
  re-export.
- [Memory and sharing](reference/memory.md) - copy and share rules,
  reference counting, and cycle collection.
- [Errors and diagnostics](reference/errors.md) - diagnostic form,
  runtime error conditions, and deliberate absences.
- [Builtins](reference/builtins.md) - `print`, `len`, conversions,
  math, and assertions.

## Standard library

- [Standard library overview](stdlib/index.md) - the closed
  builtin list and module resolution.
- [Language builtins in std](stdlib/builtins.md) - `args`,
  `env`, `exit`, and the asynchronous and thread runtime.
- [Core methods](stdlib/core-methods.md) - methods on `Maybe`,
  `Result`, arrays, strings, maps, sets, and iterators.
- [std/collections](stdlib/collections.md),
  [std/strings](stdlib/strings.md), [std/math](stdlib/math.md),
  [std/maybe](stdlib/maybe.md), [std/result](stdlib/result.md),
  [std/iter](stdlib/iter.md), [std/json](stdlib/json.md),
  [std/reflect](stdlib/reflect.md),
  [std/path](stdlib/path.md), [std/random](stdlib/random.md),
  [std/time](stdlib/time.md), [std/fs](stdlib/fs.md),
  [std/io](stdlib/io.md), [std/asynchronous](stdlib/asynchronous.md),
  [std/ffi](stdlib/ffi.md), [std/env](stdlib/env.md),
  [std/process](stdlib/process.md),
  [std/crypto](stdlib/crypto.md), [std/tcp](stdlib/tcp.md), and
  [std/testing](stdlib/testing.md).

## Command line and advanced

- [Command line reference](cli.md) - commands, flags, and exit
  codes.
- [Native testing](advanced/testing.md) - discovery, test blocks,
  assertions, setup and teardown, and exit status.
- [Intermediate representation](advanced/ir.md) - the typed
  IR the bytecode compiler and JIT consume, its invariants,
  and the dump.
- [Bytecode reference](advanced/bytecode.md) - the machine model
  and instruction set.
- [Baseline JIT](advanced/jit.md) - platform matrix, the scalar and
  general paths, ownership, and optimization.
- [Machine description and SIMD kernels](advanced/machine.md) -
  target descriptions, pattern selection, and dispatch.
- [Benchmarks](advanced/benchmarks.md) - workloads, runner, and
  methodology.
- [FreyaLSP: the language server](advanced/lsp.md) - editor
  integration over stdio: diagnostics, navigation, rename,
  completion, semantic tokens, and inlay hints.

---

Next: [Getting started](guide/getting-started.md)
