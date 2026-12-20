# Macros

Declarative macros follow the Rust `macro_rules` model: a set
of matcher/transcriber rules over token trees, never textual
substitution. A macro is declared with `macro_rules!` and
invoked as `name!(...)` in expression or statement position,
with `()`, `[]`, or `{}` delimiters.

```freya run
macro_rules! twice:
    ($e:expr) => { $e + $e }
end

macro_rules! sum:
    () => { 0 }
    ($first:expr $(, $rest:expr)*) => { $first + sum!($($rest),*) }
end

function main() -> void:
    print(twice!(21))
    print(sum!(1, 2, 3, 4))
end
// output:
// 42
// 10
```

## Matchers and fragments

A matcher is a token sequence. Literal tokens match themselves.
`$name:kind` captures a fragment: `expr` (an expression),
`ident` (one identifier), `ty` (a type), `literal` (one literal
token), `tt` (one token tree), or `stmt` (one statement).
Fragments are validated by parsing them as that kind, so a
matcher never captures half an expression. `$$` matches and
emits a literal `$`.

Repetition is `$( pattern )sep?quantifier`, where the separator
is one optional token and the quantifier is `*` (zero or more),
`+` (one or more), or `?` (zero or one). Repetitions nest, and
the transcriber repeats a group once per captured iteration:

```freya run
macro_rules! grid:
    ($([$($e:expr),*]),*) => { [$([$($e),*]),*] }
end

function main() -> void:
    let rows: int[][] = grid!([1, 2], [3, 4, 5])
    print(rows[0][1] + rows[1][2])
end
// output:
// 7
```

Rules are tried in order; the first whose matcher matches the
whole invocation wins. When none matches, the error is
`no rule of macro 'name' matches this invocation` at the
invocation span. An unknown name is `unknown macro 'name'`.
Expansion is bounded: nesting deeper than 64 (a recursive macro
with no base case) is an error naming the macro, as are an
unknown `$name` in a transcriber and an expansion that does
not parse as an expression or as statements.

## Hygiene

Identifiers the transcriber introduces are hygienic: a `let`,
`var`, `for` variable, lambda parameter, or pattern binding
written in the transcriber is renamed per expansion, so it
cannot capture or be captured by call-site names. Captured
fragments keep their call-site meaning.

```freya run
macro_rules! with_temp:
    ($e:expr) => { (fn() -> int:
        let temp: int = $e
        return temp * 2
    end)() }
end

function main() -> void:
    let temp: int = 100
    print(with_temp!(temp + 1))
    print(temp)
end
// output:
// 202
// 100
```

Free identifiers in a transcriber - names the macro body uses
but does not bind - resolve at the call site, in the caller's
module. This is a deliberate difference from Rust, where they
resolve at the definition site; write macros whose helpers are
passed in or fully qualified when that matters.

## Macros across modules

`pub macro_rules!` exports a macro. It is invoked through the
import alias, `alias.name!(...)`, or brought into scope with
`use`. A private macro invoked from another module is an
error. Expansion happens per module before name resolution, so
an expansion is checked and compiled exactly like source
written at the call site. Macros expand in expression and
statement position only; there are no item macros.

---

Previous: [Threads and channels](threads-and-channels.md) |
Next: [FFI and embedding](ffi-and-embedding.md)
