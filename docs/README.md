# Freya documentation

<p align="center">
  <img src="images/freya.png" alt="Freya: a pink hippopotamus" width="200">
</p>

Freya is a statically typed programming language implemented in C.
Programs are type-checked as a whole before anything runs, compile
to bytecode for a stack-based virtual machine, and compile further
to native code with a baseline JIT on supported platforms, and
can be translated to C++20 source. This
documentation has four parts, in the order most readers need them:
a guide that teaches the language, a reference that states the
exact rules, a standard library reference, and advanced chapters on
testing, bytecode, the JIT, benchmarks, and C++ code generation.

Every Freya example in this documentation is extracted and run or
checked by the test suite (`bazel test //:docs_examples`), so the output
shown is the output produced.

## Guide

Learn Freya in reading order, each chapter with runnable examples.

- [Getting started](guide/getting-started.md) - building, hello
  world, and the first tour.
- [Values and control flow](guide/values-and-control-flow.md) -
  scalars, strings, arrays, conditionals, and loops.
- [Functions and closures](guide/functions-and-closures.md) -
  parameters, function values, and capture rules.
- [Concise mode](guide/concise-mode.md) - the opt-in
  symbol-heavy surface syntax: juxtaposition, currying,
  sections, composition, pattern equations, comprehensions,
  and local inference.
- [Structs, enums, and pattern matching](guide/data-types.md) -
  data types, methods, tuples, match, maps, and sets.
- [Generics and traits](guide/generics-and-traits.md) - explicit
  type arguments, bounds, and operator traits.
- [Iterators and generators](guide/iterators-and-generators.md) -
  the iterator protocol, lazy adapters, and `yield`.
- [Errors and testing](guide/errors-and-testing.md) - `Option`,
  `Result`, propagation with `?`, assertions, and native tests.
- [Modules and the standard library](guide/modules-and-stdlib.md) -
  imports, visibility, re-export, and the two library layers.

## Language reference

The exact rules, chapter by chapter.

- [Lexical structure](reference/lexical.md) - source text,
  identifiers, literals, and interpolation.
- [Types](reference/types.md) - numeric and text types, composite
  types, equality, and comparison.
- [Expressions](reference/expressions.md) - grammar, precedence,
  operator semantics, indexing, and propagation.
- [Statements](reference/statements.md) - bindings, assignment,
  loops, match statements, return, and yield.
- [Declarations](reference/declarations.md) - program structure,
  functions, structs, enums, impl blocks, and patterns.
- [Generics](reference/generics.md) - explicit type arguments,
  checking, monomorphization, and limits.
- [Traits](reference/traits.md) - declaring and implementing
  traits, supertraits, trait objects, and the iterator protocol.
- [Classes](reference/classes.md) - class sugar over struct and
  impl: visibility, constructors, static methods, and properties.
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
  `env`, `exit`, and the async and thread runtime.
- [Core methods](stdlib/core-methods.md) - methods on `Option`,
  `Result`, arrays, strings, maps, sets, and iterators.
- [std/collections](stdlib/collections.md),
  [std/strings](stdlib/strings.md), [std/math](stdlib/math.md),
  [std/option](stdlib/option.md), [std/result](stdlib/result.md),
  [std/iter](stdlib/iter.md), [std/json](stdlib/json.md),
  [std/reflect](stdlib/reflect.md),
  [std/path](stdlib/path.md), [std/random](stdlib/random.md),
  [std/time](stdlib/time.md), [std/fs](stdlib/fs.md),
  [std/io](stdlib/io.md), [std/async](stdlib/async.md),
  [std/ffi](stdlib/ffi.md), [std/env](stdlib/env.md),
  [std/process](stdlib/process.md),
  [std/crypto](stdlib/crypto.md), [std/tcp](stdlib/tcp.md), and
  [std/testing](stdlib/testing.md) - one page per module, with
  signatures, semantics, and a verified example.

## Command line and advanced

- [Command line reference](cli.md) - `run`, `check`, `disasm`,
  `build`, `test`, flags, and exit codes.
- [Native testing](advanced/testing.md) - discovery, test blocks,
  assertions, setup and teardown, and exit status.
- [Intermediate representation](advanced/ir.md) - the typed
  IR both backends consume, its invariants, and the dump.
- [Bytecode reference](advanced/bytecode.md) - the machine model
  and instruction set.
- [Baseline JIT](advanced/jit.md) - platform matrix, the scalar and
  general paths, ownership, and optimization.
- [Machine description and SIMD kernels](advanced/machine.md) -
  target descriptions, pattern selection, and dispatch.
- [Benchmarks](advanced/benchmarks.md) - workloads, runner, and
  methodology.
- [C++ code generation](advanced/cpp-codegen.md) - the
  `freya build --target cpp` target, supported subset, and memory
  model.
- [FreyaLSP: the language server](advanced/lsp.md) - editor
  integration over stdio: diagnostics, navigation, rename,
  completion, semantic tokens, and inlay hints.

---

Next: [Getting started](guide/getting-started.md)
