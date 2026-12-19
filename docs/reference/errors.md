# Errors and diagnostics

## Diagnostics

Diagnostics have the form `file:line:column: error: message`. The
whole program, across every imported module, is parsed and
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
# error: expected int, found string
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
# error: overflow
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

- Async, concurrency, threads, and FFI are out of scope for this
  version. Generators are the cooperative, single-threaded
  suspension mechanism; there is no value sent back into a
  generator, no `yield` delegation syntax, and no generator methods.
- There is no package manager or LSP, and no macros, class
  inheritance, exceptions, or null: `Option` and `Result` with
  `match` and `?` are the explicit forms.

---

Previous: [Memory and sharing](memory.md) | Next: [Builtins](builtins.md)
