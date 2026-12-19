# Lexical structure

This reference states the exact language rules. The
[guide](../guide/getting-started.md) teaches the same material in
reading order.

## Source text

Source text must be valid UTF-8. Invalid UTF-8 never enters a
string silently, in source or at runtime. Statements are terminated
by a newline. An expression may continue on the next line after a
binary operator, after `=`, inside `()`, `[]`, and `{}`, or before
a `.method` in a chain. Indentation carries no meaning. Comments
start with `#` and run to the end of the line.

```freya run
function main() -> void:
    # A comment runs to the end of the line.
    let total: int = 1 +
        2
    print(total)
end
# output:
# 3
```

## Identifiers and keywords

An identifier is a name for a variable, parameter, field, function,
type, or module alias. The words `test`, `setup`, `teardown`, and
`skip` are recognized only in test-block position and remain
ordinary identifiers elsewhere, so `function test(n: int) -> int:`
and `let skip: int = 1` keep working. The words `generator` and
`yield` are reserved.

The names `Option`, `Result`, `Pair`, `Iterator`, `Map`, `Set`,
`JsonValue`, `Some`, `None`, `Ok`, and `Err` are reserved for the
builtin types and variants, as are the builtin trait names `Add`,
`Sub`, `Mul`, `Div`, `Mod`, `Neg`, `Eq`, `Ord`, and `Hash`.

## Literals

Integer literals are decimal. A sized literal carries an adjacent
suffix: `42i32`, `42u32`, `42u64`, `1.5f32`, `2f32`. A plain literal
is always `int` or `float`, even where a sized type is annotated,
so `let x: i32 = 1` is a type error and `let x: i32 = 1i32` is
required. Any other adjacent suffix is a diagnostic. A suffixed
literal outside its type range is a diagnostic, except the signed
minima written with a leading `-`: `-2147483648i32` and
`-9223372036854775808`.

```freya run
function main() -> void:
    let answer: i32 = 40i32 + 2i32
    let biggest: u64 = 18446744073709551615u64
    print(answer)
    print(biggest)
    print(biggest.wrapping_add(1u64))
    print(0.1f32 + 0.2f32)
end
# output:
# 42
# 18446744073709551615
# 0
# 0.300000012
```

String literals are double-quoted and support the escapes `\n`,
`\t`, `\r`, `\\`, `\"`, `\'`, `\0`, and `\u{...}` with a hex Unicode
scalar value; surrogates and values above U+10FFFF are diagnostics.
A `char` literal is single-quoted and holds exactly one scalar
value: `'a'`, `'\n'`, `'\u{1F600}'`. Boolean literals are `true`
and `false`.

## String interpolation

Inside a string literal, `{expr}` interpolates a scalar expression,
formatted as `print` formats it. `{{` is a literal brace. An
optional format spec follows the expression: `{expr:width}`,
`{expr:width.precision}`, or `{expr:.precision}`. Width pads with
spaces on the left to that many codepoints. Precision is decimal
places for `float` and `f32`, and a maximum codepoint count for
`string` and `char`; precision on other types is a type error.
Width and precision are at most 1000.

```freya run
function main() -> void:
    let name: string = "freya"
    let n: int = 42
    print("hello, {name}! n={n + 1}")
    print("{{literal} brace")
    print("{42:5}|{3.14159:.2}")
end
# output:
# hello, freya! n=43
# {literal} brace
#    42|3.14
```

## Operators as tokens

`a--b` lexes `--` as the decrement token, so write `a - -b` with
spaces for subtracting a negative. The propagation operator `?` is
written adjacent to its operand (`f()?`); the conditional keeps
whitespace before its `?` (`cond ? a : b`). Adjacency is what
distinguishes the two, and `cond? a : b` parses as propagation and
is an error. The full operator table is in
[Expressions](expressions.md#operator-precedence).

---

Previous: [Modules and the standard library](../guide/modules-and-stdlib.md) | Next: [Types](types.md)
