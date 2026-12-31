# Errors and diagnostics

## Diagnostics

Diagnostics start with the stable header
`file:line:column: error[CODE]: message`, followed by the
offending source line with a caret span under the exact
bytes the diagnostic points at, a label after the carets,
`= expected:` and `= found:` lines when the mismatch has
structured values, and a `= help:` line.
The rendering is Rust-style:

```text
main.frey:3:8: error[E0301]: unknown variable 'cuont'
  |
3 |     print(cuont)
  |           ^^^^^ not found in this scope
  = help: did you mean 'count'?
```

Every diagnostic is structured at its call site: the code, caret label,
help line, and expected/found values are chosen where the error is
known, never guessed from the message text. Codes are stable and grouped
by class: `E01xx` lexer, `E02xx` parser, `E03xx` names, `E04xx` types,
`E05xx` arguments, `E06xx` mutability, `E07xx` privacy, `E08xx`
constructors, `E09xx` modules, `E10xx` runtime, `E11xx` build,
`E13xx` compiler internals,
`E14xx` captures, `E15xx` FFI and unsafe, `E16xx` concurrency,
`E17xx` patterns, `E18xx` generics, and `E19xx` tools, `E20xx`
annotations. Every
diagnostic carries a caret span with a label and a `= help:` line; type,
annotation, and syntax mismatches also carry structured `= expected:`
and `= found:` lines. Did-you-mean suggestions cover unknown variables,
functions, types, structure fields, enumeration variants, and `std.` functions
when a close name exists. Tabs in the source line expand to four-column
tab stops so the carets align, and a very long line is windowed around
the span instead of printed whole. The language server publishes the
same code, label, expected, found, and help for each diagnostic.

## Error index

| Code | Meaning |
|---|---|
| `E0000` | internal error |
| `E0101` | invalid character |
| `E0102` | unterminated literal or comment |
| `E0103` | invalid escape sequence |
| `E0104` | invalid literal |
| `E0105` | invalid source encoding |
| `E0106` | literal out of range |
| `E0201` | expected a token or construct |
| `E0202` | unexpected token |
| `E0203` | removed spelling |
| `E0204` | nesting too deep |
| `E0205` | invalid declaration |
| `E0206` | too many diagnostics |
| `E0207` | module access spelling |
| `E0208` | invalid format specification |
| `E0209` | explicit visibility required |
| `E0301` | unknown variable |
| `E0302` | unknown function |
| `E0303` | unknown type |
| `E0304` | unknown member |
| `E0305` | duplicate declaration |
| `E0306` | shadow declaration |
| `E0401` | type mismatch |
| `E0402` | invalid type |
| `E0403` | wrong number of type arguments |
| `E0404` | trait bound not satisfied |
| `E0405` | operator not defined for these operands |
| `E0406` | recursive type |
| `E0407` | cannot infer a type |
| `E0408` | missing type annotation |
| `E0409` | missing return |
| `E0410` | type requirement not met |
| `E0411` | unused Result value |
| `E0501` | wrong number of arguments |
| `E0502` | invalid named argument |
| `E0503` | value is not callable |
| `E0601` | assignment to an immutable binding |
| `E0602` | mutating method on an immutable receiver |
| `E0701` | private member access |
| `E0801` | invalid constructor use |
| `E0802` | invalid constructor fields |
| `E0901` | module not found |
| `E0902` | import cycle |
| `E0903` | module has no such declaration |
| `E0904` | invalid import |
| `E0905` | ambiguous or duplicate import |
| `E0906` | duplicate declaration in one module |
| `E1001` | arithmetic error |
| `E1002` | index or slice out of bounds |
| `E1003` | assertion failure |
| `E1004` | call depth exceeded |
| `E1005` | conversion out of range |
| `E1006` | native or FFI failure |
| `E1007` | runtime failure |
| `E1008` | resource limit exceeded |
| `E1009` | concurrency failure |
| `E1010` | invalid runtime state |
| `E1101` | invalid build configuration |
| `E1102` | missing build input |
| `E1103` | sandbox capability denial |
| `E1104` | package or dependency error |
| `E1105` | build input/output failure |
| `E1106` | invalid build graph |
| `E1302` | compiler internal error |
| `E1303` | invalid intermediate representation |
| `E1401` | capture not declared |
| `E1402` | invalid capture list |
| `E1501` | unsafe expression required |
| `E1502` | invalid FFI signature |
| `E1503` | invalid native declaration |
| `E1601` | value cannot cross a thread boundary |
| `E1602` | invalid asynchronous use |
| `E1603` | invalid select statement |
| `E1604` | task or task group ownership: unconsumed, consumed twice, stored in a place left unconsumed, spawned into a joined group, or consumed through a borrow |
| `E1701` | non-exhaustive match |
| `E1702` | invalid pattern |
| `E1703` | unreachable pattern |
| `E1801` | generic instantiation limit |
| `E1901` | file outside the module tree |
| `E1902` | command line usage error |
| `E2001` | invalid annotation |
| `W2002` | deprecated use (warning) |
| `W2003` | discarded result (warning) |
| `W2004` | too many warnings (warning) |
| `E2101` | invalid overload set |
| `E2102` | ambiguous overload call |
| `E2103` | no matching overload |

Syntax errors recover: the parser synchronizes to the next
statement line, declaration member, or top-level declaration
and keeps going, so one run reports independent syntax
errors across the file instead of stopping at the first.
One mistake reports once; follow-on errors inside the same
construct are suppressed rather than cascaded. Diagnostics
share one budget across every stage (lexer, parser, checker,
runtime): a run reports at most 32 errors and 32 warnings,
and further diagnostics of a severity are counted by one
summary diagnostic (`E0206` for errors, `W2004` for
warnings) naming how many were suppressed. Warnings never
consume the error budget, so a warning flood cannot hide a
later error, and suppressed errors still fail the run. The whole program, across every imported module, is parsed and
type-checked before execution. Any parse or type error prevents
the program from running at all, including `print` statements that
precede the error in source order. A missing imported file, and a
parse or type error in an imported module, are reported with that
file's path and location.

```freya compile-error
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print("before")

    IMMUTABLE VALUE VARIABLE count: integer = "three"

    print(count)
END FUNCTION main
```

**Error**

```text
expected integer, found string
```

Exhaustiveness failures name a witness pattern, bound violations
name the type and the bound, and import cycles name the cycle.
Generic instantiation is bounded (512 distinct instantiations,
type nesting depth 32) so recursive expansion is a compile-time
error, never a hang.

Warnings use the same rendering with a `warning[CODE]`
header and do not prevent building or running: `W2002` for a
use of a `deprecated::warning()` declaration, `W2003` for a
discarded `must_use()` result, and `W2004` for the summary
when warnings pass the diagnostic budget above. The command line prints each
warning once; the language server publishes warnings at
severity 2.

## Runtime errors

Runtime errors are reported in the same format, with the
source location of the operation, a caret span, a label, and a
help line, and exit with status 1. They never crash the virtual
machine. The conditions are:

- Integer overflow in `+`, `-`, `*`, `**`, negation, `abs`, and the
  minimum divided by `-1`, for every integer type. The explicit
  wrapping methods are the alternative; see [Types](types.md).
- Division or modulo by zero, including float division by zero and
  floor division by zero. A negative `integer` exponent.
- An out-of-range shift count, an out-of-bounds array, string, or
  map index, and out-of-range slice bounds. Slice bounds are never
  clamped.
- A negative string repeat count, or a repeat result over 64 MiB.
- A numeric conversion out of range, or of NaN or an infinity to an
  integer target. `n AS character` where `n` is not a Unicode scalar.
- `sqrt` of a negative value. A failed assertion, at the assertion
  location. `panic(value)`, carrying the value. An `OTHERWISE
  ERROR` panic boundary in a `void`-returning function, carrying
  the `Failure` error value, and an `OTHERWISE ABSENT` boundary on
  `None`.
- Exceeding 256 nested calls. Generator nesting counts toward the
  same limit.
- `time::sleep_ms` with a negative duration, `random::integer` with
  `min > max`, invalid UTF-8 from `io::read_line`, `env`, or
  `args`, and stringifying a non-finite JSON number or nesting
  deeper than 128.

```freya runtime-error
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE biggest: integer = 9223372036854775807

    print(biggest + 1)
END FUNCTION main
```

**Error**

```text
overflow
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
`json::parse` returns `Failure` with a byte offset. Parsing strings
to numbers returns `Result`. Absence from a map, an empty array
pop, and an absent environment variable are `Maybe` values.
Propagation with `OTHERWISE ERROR` turns those values into early returns without
changing the error. See [std/fs](../stdlib/fs.md) and
[std/json](../stdlib/json.md).

## Dynamic dispatch, classes, and tools

Trait objects (`SHARED DYNAMIC Trait`) and supertraits are part of the
language; see [Traits](traits.md). Classes are syntax sugar over a
structure and its inherent implement, with no class inheritance; see
[Classes](classes.md). The formatter, REPL, and debugger ship as
the `freya fmt`, `freya repl`, and `freya debug` commands; see the
[Command line reference](../cli.md).

## Deliberately absent

- There is no class inheritance,
  exceptions, or null: `Maybe` and `Result` with `MATCH`,
  `OTHERWISE ERROR`, and `OTHERWISE ABSENT` are the explicit
  forms.
- Generators take no sent-back value and have no `YIELD`
  delegation syntax or generator methods; asynchronous functions are
  the readiness-driven suspension mechanism.

---

Previous: [Memory and sharing](memory.md) | Next: [Builtins](builtins.md)
