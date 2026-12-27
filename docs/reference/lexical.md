# Lexical structure

This reference states the exact language rules. The
[guide](../guide/getting-started.md) teaches the same material in
reading order.

## Source text

Source text must be valid UTF-8. Invalid UTF-8 never enters a
string silently, in source or at runtime. A UTF-8 byte order
mark at the start of a file is skipped. A newline is LF, CRLF,
or CR: each form is one line break, so a program lexes identically
whatever line endings its file carries, including mixed endings in
one file and a final line with no newline. Diagnostics count each
form as one line, so a CRLF file reports the same line and column
as the same program with LF endings. Statements are terminated by
a newline. An expression may continue on the next line after a
binary operator, after `=`, inside `()`, `[]`, and `{}`, or before
a `.method` in a chain. Indentation carries no meaning. A line comment starts with
`//` and runs to the end of the line. A block comment starts with
`/*` and ends with `*/`; block comments nest, so an inner `/*`
needs its own `*/` and commenting out code that contains a block
comment works. A block comment with no newline inside is plain
whitespace; one spanning a newline terminates the statement like
the line break it spans. An unterminated block comment is a
diagnostic at its opening span. There is no `#` comment.

```freya run
private function main() returns void:
    // A line comment runs to the end of the line.
    /* A block comment /* nests */ like this. */
    variable total: integer = 1 +
        2
    print(total)
end
// output:
// 3
```

## Identifiers and keywords

An identifier is a name for a variable, parameter, field, function,
type, or module (an `as` alias, or one segment of a bound full module
path). Identifiers are ASCII-only: an ASCII letter or `_` followed by
ASCII letters, digits, and `_`. A non-ASCII character in code is one
`E0101` diagnostic per identifier run, naming the character and its
codepoint; non-ASCII text belongs in a string or comment, where UTF-8 is
ordinary text. Source files are UTF-8; invalid UTF-8 is a single `E0105`
diagnostic. The words `test`, `setup`, `teardown`, and `skip` are
recognized only in test-block position and remain ordinary identifiers
elsewhere, so `function test(n: integer) returns integer:` and `variable
skip: integer = 1` keep working. The words `generator` and `yield` are
reserved, as are `asynchronous`, `await`, and `unsafe`. `macro_rules`
is contextual: it introduces a macro declaration only in declaration
position before `!`, and remains an ordinary identifier elsewhere. The
`$` token and the `!` token appear only in macro declarations and
invocations.

The names `Option`, `Result`, `Pair`, `Iterator`, `Map`, `Set`,
`JsonValue`, `Some`, `None`, `Success`, and `Failure` are reserved for the
builtin types and variants, as are the builtin trait names `Add`,
`Sub`, `Mul`, `Div`, `Mod`, `Neg`, `Eq`, `Ord`, and `Hash`.

`native` and `foreign` are contextual: they introduce a native
or foreign declaration only in declaration position before
`function`, and remain ordinary identifiers elsewhere, so a
variable or field named `native` or `foreign` keeps working.

`reference` is contextual: it introduces a reference binding
only where a binding, parameter, field, pattern binding, or
return mode is expected and another identifier follows, and
remains an ordinary identifier elsewhere, so a variable,
field, parameter, or type named `reference` keeps working.

`new`, `mutable`, and `variable` are reserved keywords: `new`
introduces a constructor expression (`new Point(10, 20)`), and
`mutable` and `variable` introduce binding declarations. The
names `var`, `int`, `pub`, `let`, and `fn` are ordinary
identifiers.

`use` is a reserved keyword: it introduces a use binding or a
re-export (see [Modules](modules.md)) and cannot name a variable,
parameter, field, function, or type. `public` and `private` are
reserved keywords: they declare visibility and cannot name a
variable, parameter, field, function, or type. The words
`returns` and `constant` are contextual: `returns` introduces a
return type after a parameter list, and `constant` introduces a
constant declaration after a visibility; elsewhere each remains
an ordinary identifier. The words `class`, `static`, `property`,
`constructor`, and `dynamic` are contextual. `class` is special
only in declaration position, `static`, `property`, and
`constructor` only
where a class member is expected, and `dynamic` only in type position
before a trait name; elsewhere each remains an ordinary identifier,
so existing identifiers with those names keep working. See
[Classes](classes.md) and [Traits](traits.md).

## Literals

Integer literals are decimal. A sized literal carries an adjacent
suffix: `42i32`, `42u32`, `42u64`, `1.5f32`, `2f32`. A plain literal
is always `integer` or `float`, even where a sized type is annotated,
so `variable x: i32 = 1` is a type error and `variable x: i32 = 1i32` is
required. Any other adjacent suffix is a diagnostic. A suffixed
literal outside its type range is a diagnostic, except the signed
minima written with a leading `-`: `-2147483648i32` and
`-9223372036854775808`.

```freya run
private function main() returns void:
    variable answer: i32 = 40i32 + 2i32
    variable biggest: u64 = 18446744073709551615u64
    print(answer)
    print(biggest)
    print(biggest.wrapping_add(1u64))
    print(0.1f32 + 0.2f32)
end
// output:
// 42
// 18446744073709551615
// 0
// 0.300000012
```

String literals are double-quoted and support the escapes `\n`,
`\t`, `\r`, `\\`, `\"`, `\'`, `\0`, and `\u{...}` with a hex Unicode
scalar value; surrogates and values above U+10FFFF are diagnostics.
A literal newline of any form (LF, CRLF, or CR) cannot appear in a
string or `character` literal, and a backslash at the end of a line is
not a line continuation; write `\n` or `\r` for those characters
as data. A `character` literal is single-quoted and holds exactly one
scalar value: `'a'`, `'\n'`, `'\u{1F600}'`. Boolean literals are
`true` and `false`.

## String interpolation

Inside a string literal, `{expr}` interpolates a scalar expression,
formatted as `print` formats it. The interpolated expression may
span lines; the literal text around it may not contain a literal
newline, as above. `{{` is a literal brace. An
optional format spec follows the expression: `{expr:width}`,
`{expr:width.precision}`, or `{expr:.precision}`. Width pads with
spaces on the left to that many codepoints. Precision is decimal
places for `float` and `f32`, and a maximum codepoint count for
`string` and `character`; precision on other types is a type error.
Width and precision are at most 1000.

```freya run
private function main() returns void:
    variable name: string = "freya"
    variable n: integer = 42
    print("hello, {name}! n={n + 1}")
    print("{{literal} brace")
    print("{42:5}|{3.14159:.2}")
end
// output:
// hello, freya! n=43
// {literal} brace
//    42|3.14
```

## Operators as tokens

`a--b` lexes `--` as the decrement token, so write `a - -b` with
spaces for subtracting a negative. The conditional `?` keeps
whitespace before it (`cond ? a : b`); an adjacent `?` such as
`f()?` is a parse error, because propagation is spelled
`f() otherwise error`. The words `case`, `otherwise`, `error`, and
`absent` are contextual: they keep working as ordinary identifiers
outside the positions that introduce them. The full operator
table is in [Expressions](expressions.md#operator-precedence).

---

Previous: [Modules and the standard library](../guide/modules-and-stdlib.md) | Next: [Types](types.md)
