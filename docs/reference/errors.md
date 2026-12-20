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
`E0005` sandbox capability denial, and `E0000` for other
errors. Did-you-mean suggestions cover unknown variables,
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
    let count: int = "three"
    print(count)
end
// error: expected int, found string
```

Exhaustiveness failures name a witness pattern, bound violations
name the type and the bound, and import cycles name the cycle.
Generic instantiation is bounded (512 distinct instantiations,
type nesting depth 32) so recursive expansion is a compile-time
error, never a hang.

## Runtime errors

Runtime errors are reported with the source location of the
operation and exit with status 1. They never crash the virtual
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
- `std.sleep_ms` with a negative duration, `std.random_int` with
  `min > max`, invalid UTF-8 from `std.read_line`, `std.env`, or
  `std.args`, and stringifying a non-finite JSON number or nesting
  deeper than 128.

```freya runtime-error
function main() -> void:
    let biggest: int = 9223372036854775807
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
`std.read_file` and `std.write_file` return `Result`, and
`std.json_parse` returns `Err` with a byte offset. Parsing strings
to numbers returns `Result`. Absence from a map, an empty array
pop, and an absent environment variable are `Option` values.
Propagation with `?` turns those values into early returns without
changing the error. See
[The native std namespace](../stdlib/native.md).

## Dynamic dispatch, classes, and tools

Trait objects (`dyn Trait`) and supertraits are part of the
language; see [Traits](traits.md). Classes are syntax sugar over a
struct and its inherent impl, with no class inheritance; see
[Classes](classes.md). The formatter, REPL, and debugger ship as
the `freya fmt`, `freya repl`, and `freya debug` commands; see the
[Command line reference](../cli.md).

## Deliberately absent

- There is no package manager or LSP, and no class inheritance,
  exceptions, or null: `Option` and `Result` with `match` and
  `?` are the explicit forms.
- Generators take no sent-back value and have no `yield`
  delegation syntax or generator methods; async functions are
  the readiness-driven suspension mechanism.

---

Previous: [Memory and sharing](memory.md) | Next: [Builtins](builtins.md)
