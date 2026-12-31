# Freya documentation

<p align="center">
  <img src="images/freya.png" alt="Freya: a pink hippopotamus" width="200">
</p>

Freya is a statically typed programming language implemented in C.
Programs are type-checked as a whole before anything runs, compile
to bytecode for a stack-based virtual machine, and compile further
to native code with a baseline JIT on supported platforms.
Freya is VM and JIT only: programs run with `freya run`, and
deployment ships the interpreter with the program sources. This
documentation has four parts, in the order most readers need them:
a guide that teaches the language, a reference that states the
exact rules, a standard library reference, and advanced chapters on
testing, the intermediate representation, bytecode, the JIT, the
machine description, benchmarks, and the language server.

Every Freya example in this documentation is extracted and run or
checked by the test suite, so the output shown is the output
produced, and every example stands in the canonical `freya fmt`
layout: tab indentation, `END` aligned with its opener, and blank
lines between logic groups.

## Design principles

Freya is oriented toward explicitness, consistency, and
readability. The surface syntax states what a program does
instead of leaving it to convention or inference:

- Keywords are full words in uppercase, so declarations,
  control flow, and binding forms are visible at a glance.
- Generic parameters carry explicit bounds, and every generic
  type annotation carries its full type arguments.
- Operators that compare, bind, index, or construct are words
  (`EQUAL`, `BIND ... TO ...`, `AT`, `ARRAY ... END`,
  `OF`), so no symbol carries a second, hidden meaning.
- Mutation and conversion are written out: assignment is a
  `BIND` statement, shadowing is marked with `SHADOW`, and
  values are never converted implicitly.

The same form means the same thing everywhere it appears, and
a reader should be able to tell what a line does from the line
itself.

## Guide

Learn Freya in reading order, each chapter with runnable examples.

- [Getting started](guide/getting-started.md) - building, hello
  world, and the first tour.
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

The exact rules, chapter by chapter.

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
  [std/testing](stdlib/testing.md) - one page per module, with
  signatures, semantics, and a verified example.

## Command line and advanced

- [Command line reference](cli.md) - `run`, `check`, `disasm`,
  `build`, `TEST`, flags, and exit codes.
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
