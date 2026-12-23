# Errors and diagnostics

## Diagnostics

Diagnostics start with the stable header
`file:line:column: error[CODE]: message`, followed by the
offending source line with a caret span under the exact
bytes the diagnostic points at, a label after the carets
when one applies, and a `= help:` line for suggestions.
The rendering is Rust-style:

```text
main.frey:3:8: error[E0001]: unknown variable 'cuont'; did you mean 'count'?
  |
3 |     print(cuont)
  |           ^^^^^ not found in this scope
  = help: did you mean 'count'?
```

Codes are stable: `E0001` unknown name, `E0002` type
mismatch, `E0003` argument error, `E0004` syntax error,
`E0005` sandbox capability denial, `E0006` mutability and
removed-spelling errors (`let`, `Type::new(...)`, assignment to
an immutable `var`), `E0007` private-member access, `E0008`
missing type annotation, `E0009` constructor errors, `E0010`
module and import errors, `E0011` runtime errors, `E0012`
capture errors (an undeclared, unused, duplicate, or global
capture, and a `mutable var` capture passed directly to
`thread_spawn`), `E0013` annotation errors (unknown,
misapplied, reserved, or malformed annotations; see
[Annotations](annotations.md)), and `E0000`
for other errors. Every diagnostic carries a caret span with a
label, and a `= help:` line whenever a concrete fix is known:
expected/found types for mismatches, a suggested annotation for
a missing one, `mutable var` for an immutable assignment, and
the `new Type(...)` form for the removed constructor spelling. Did-you-mean suggestions cover unknown variables,
functions, types, struct fields, enum variants, and
`std.` functions when a close name exists. Tabs in the
source line expand to four-column tab stops so the carets
align, and a very long line is windowed around the span
instead of printed whole.

Syntax errors recover: the parser synchronizes to the next
statement line, declaration member, or top-level declaration
and keeps going, so one run reports independent syntax
errors across the file instead of stopping at the first.
One mistake reports once; follow-on errors inside the same
construct are suppressed rather than cascaded, and a run
caps its syntax diagnostics with a note when the cap is
reached. The whole program, across every imported module, is parsed and
type-checked before execution. Any parse or type error prevents
the program from running at all, including `print` statements that
precede the error in source order. A missing imported file, and a
parse or type error in an imported module, are reported with that
file's path and location.

```freya compile-error
function main() -> void:
    print("before")
    var count: int = "three"
    print(count)
end
// error: expected int, found string
```

Exhaustiveness failures name a witness pattern, bound violations
name the type and the bound, and import cycles name the cycle.
Generic instantiation is bounded (512 distinct instantiations,
type nesting depth 32) so recursive expansion is a compile-time
error, never a hang.

Warnings use the same rendering with a `warning[CODE]`
header and do not prevent building or running: `W0001` for a
use of a `@deprecated::warning` declaration and `W0002` for a
discarded `@must_use` result. The command line prints each
warning once; the language server publishes warnings at
severity 2.

## Runtime errors

Runtime errors are reported in the same format, with the
source location of the operation, a caret span, a label, and a
help line when a fix is known, and exit with status 1. They never crash the virtual
machine. The conditions are:

- Integer overflow in `+`, `-`, `*`, `**`, negation, `abs`, and the
  minimum divided by `-1`, for every integer type. The explicit
  wrapping methods are the alternative; see [Types](types.md).
- Division or modulo by zero, including float division by zero and
  floor division by zero. A negative `int` exponent.
- An out-of-range shift count, an out-of-bounds array, string, or
  map index, and out-of-range slice bounds. Slice bounds are never
  clamped.
- A negative string repeat count, or a repeat result over 64 MiB.
- A numeric conversion out of range, or of NaN or an infinity to an
  integer target. `char(n)` where `n` is not a Unicode scalar.
- `sqrt` of a negative value. `expect` on `None` or `Err`, carrying
  the given message. A failed assertion, at the assertion location.
- Exceeding 256 nested calls. Generator nesting counts toward the
  same limit.
- `time::sleep_ms` with a negative duration, `random::int` with
  `min > max`, invalid UTF-8 from `io::read_line`, `env`, or
  `args`, and stringifying a non-finite JSON number or nesting
  deeper than 128.

```freya runtime-error
function main() -> void:
    var biggest: int = 9223372036854775807
    print(biggest + 1)
end
// error: overflow
```

A runtime error inside a generator propagates to the pull that
resumed it, with the location inside the generator; elements
already yielded stay yielded, and the generator is done. Pulling a
generator from inside its own body, through an alias, is a runtime
error, never a reentrant resume.

JIT execution is observably identical to VM execution: same output,
exit status, and runtime diagnostics. See
[Baseline JIT](../advanced/jit.md#semantics).

## What is not an error channel

File and JSON failures are values, not runtime errors:
`fs::read` and `fs::write` return `Result`, and
`json::parse` returns `Err` with a byte offset. Parsing strings
to numbers returns `Result`. Absence from a map, an empty array
pop, and an absent environment variable are `Option` values.
Propagation with `?` turns those values into early returns without
changing the error. See [std/fs](../stdlib/fs.md) and
[std/json](../stdlib/json.md).

## Dynamic dispatch, classes, and tools

Trait objects (`dyn Trait`) and supertraits are part of the
language; see [Traits](traits.md). Classes are syntax sugar over a
struct and its inherent impl, with no class inheritance; see
[Classes](classes.md). The formatter, REPL, and debugger ship as
the `freya fmt`, `freya repl`, and `freya debug` commands; see the
[Command line reference](../cli.md).

## Deliberately absent

- There is no class inheritance,
  exceptions, or null: `Option` and `Result` with `match` and
  `?` are the explicit forms.
- Generators take no sent-back value and have no `yield`
  delegation syntax or generator methods; async functions are
  the readiness-driven suspension mechanism.

---

Previous: [Memory and sharing](memory.md) | Next: [Builtins](builtins.md)
