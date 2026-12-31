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
binary operator, after `=`, inside `()`, `ARRAY ... END`, and `{}`, or before
a `.method` in a chain. Indentation carries no meaning. There is
no line comment: a slash is division, so two slashes are a plain
parse error. A block comment starts with `/*` and ends with
`*/`; block comments nest, so an inner `/*` needs its own `*/`
and commenting out code that contains a block comment works. A
block comment with no newline inside is plain whitespace; one
spanning a newline terminates the statement like the line break
it spans. An unterminated block comment is a diagnostic at its
opening span. There is no `#` comment.

A structured documentation block stands before a declaration:
a top-level declaration, a test, setup, or teardown block, or a
member declaration (a structure or class field, a class, trait,
or implement method, a property, a constructor, or an
enumeration variant). The word
`COMMENT` alone on a line opens it and `END COMMENT` alone on
a line closes it; a member block is indented with its member.
In the canonical layout the section headers and their content
indent one tab past the `COMMENT` line, each section closes
aligned with its header, `END COMMENT` aligns with
`COMMENT`, and one blank line separates the sections. Section content loses the section header's indent,
so whitespace past that indent is data. Inside, the sections
`DESCRIPTION`, `EXAMPLE`, `OUTPUT`, and `RETURNS` are each
optional, at most once, and closed by `END DESCRIPTION`,
`END EXAMPLE`, `END OUTPUT`, and `END RETURNS`. `COMMENT` in
any other position is an ordinary identifier. The `EXAMPLE`
section holds statements in the documented module's scope:
the compiler syntax-checks and type-checks them on every
build, so a broken example is a compile error at the example
line. An example without an `OUTPUT` section is never
executed. With an `OUTPUT` section, which requires an
`EXAMPLE` section, the example is an example test: `freya
test` executes it as a test named for its declaration, for
example `example for add` or `example for Point.x`, and
compares its stdout exactly with the `OUTPUT` text, each
`OUTPUT` line terminated by a newline, blank lines included;
an empty `OUTPUT` section expects empty stdout. The long
section form states the other exact ending in full:
`OUTPUT WITHOUT TRAILING NEWLINE`, closed by `END OUTPUT
WITHOUT TRAILING NEWLINE`, compares stdout exactly with the
section lines joined by newlines and no final newline, so
output that does not end in a newline is expressible exactly.
The two `OUTPUT` forms are one section: writing both is a
duplicate-section error, and the `END` line must spell the
form the header spelled. A mismatch fails the test and names
the declaration, with the expected and actual stdout. An
ordinary run never executes the example. A block that does
not precede a declaration is a plain error. The language
server shows the sections in hover and completion
documentation for declarations and members alike, and `freya
doc` emits them as Markdown, with the `EXAMPLE` code followed
by a Results block holding its `OUTPUT`. An internal note is a
block comment.

```freya run
COMMENT
    DESCRIPTION
    Adds two integers.
    END DESCRIPTION

    EXAMPLE
    print(add(2, 3))
    END EXAMPLE

    OUTPUT
    5
    END OUTPUT

    RETURNS
    The sum.
    END RETURNS
END COMMENT
PRIVATE FUNCTION add(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer:
    RETURN a + b
END FUNCTION add

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(add(1, 2))
END FUNCTION main
```

**Results**

```text
3
```

A member block documents the member, and its example test is
named for the member. The second example writes stdout with
no trailing newline through the C library, and the long
`OUTPUT` form states that ending exactly:

```freya test
PUBLIC STRUCTURE Point:
    COMMENT
        DESCRIPTION
        The horizontal coordinate.
        END DESCRIPTION

        EXAMPLE
        print(NEW Point(x: 1, y: 2).x)
        END EXAMPLE

        OUTPUT
        1
        END OUTPUT
    END COMMENT
    PUBLIC MUTABLE VALUE FIELD x: integer
    PUBLIC MUTABLE VALUE FIELD y: integer
END STRUCTURE Point

COMMENT
    EXAMPLE
    UNSAFE putchar(53)
    END EXAMPLE

    OUTPUT WITHOUT TRAILING NEWLINE
    5
    END OUTPUT WITHOUT TRAILING NEWLINE
END COMMENT
PRIVATE UNSAFE FOREIGN FUNCTION putchar(IMMUTABLE VALUE c: integer) RETURNS IMMUTABLE VALUE integer FROM LIBRARY "c" SYMBOL "putchar"
```

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    /* A block comment /* nests */ like this. */
    IMMUTABLE VALUE VARIABLE total: integer = 1 +
        2
    print(total)
END FUNCTION main
```

**Results**

```text
3
```

## Identifiers and keywords

An identifier is a name for a variable, parameter, field, function,
type, or module (an `AS` alias, or one segment of a bound full module
path). Identifiers are ASCII-only: an ASCII letter or `_` followed by
ASCII letters, digits, and `_`. A non-ASCII character in code is one
`E0101` diagnostic per identifier run, naming the character and its
codepoint; non-ASCII text belongs in a string or comment, where UTF-8 is
ordinary text. Source files are UTF-8; invalid UTF-8 is a single `E0105`
diagnostic. Keywords are full words in uppercase; a lowercase or
mixed-case spelling is a plain parse error. The words `TEST`,
`SETUP`, `TEARDOWN`, and `SKIP` are recognized only in test-block
position and remain ordinary identifiers elsewhere, so a function
named `TEST` and a variable named `skip` keep working. The words
`GENERATOR` and `YIELD` are reserved, as are `ASYNCHRONOUS`,
`AWAIT`, and `UNSAFE`. The characters `$` and `!` are not
tokens outside string literals and comments; writing one is
a plain lexical error.

The names `Maybe`, `Result`, `Pair`, `Iterator`, `Map`, `Set`, and
`JsonValue` are reserved for the builtin types, as are the builtin
trait names `Add`, `Sub`, `Mul`, `Div`, `Mod`, `Neg`, `Eq`, `Ord`,
and `Hash`. The builtin variant names `Some`, `None`, `Success`, and
`Failure` name the variants bare; a scoped binding with one of those
names must declare the shadow with `SHADOW`, and the variant then
stays available qualified, as `Maybe::Some`.

`NATIVE` and `FOREIGN` are contextual: `NATIVE` introduces a
native declaration only in declaration position before
`FUNCTION`, `FOREIGN` introduces a foreign declaration only
after `UNSAFE` in declaration position before `FUNCTION`, and
both remain ordinary identifiers elsewhere, so a variable or
field named `NATIVE` or `FOREIGN` keeps working.

`REFERENCE` is contextual: it introduces a reference binding
only where a binding, parameter, field, pattern binding, or
return mode is expected and another identifier follows, and
remains an ordinary identifier elsewhere, so a variable,
field, parameter, or type named `REFERENCE` keeps working.

`NEW`, `MUTABLE`, and `VARIABLE` are reserved keywords: `NEW`
introduces a constructor expression (`NEW Point(10, 20)`), and
`MUTABLE` and `VARIABLE` introduce binding declarations. The
names `var`, `int`, `pub`, `let`, and `fn` are ordinary
identifiers.

`IMPORT` is a reserved keyword: it introduces the names an
import binds (see [Modules](modules.md)) and cannot name a
variable, parameter, field, function, or type. `FROM` is
contextual: it starts an import declaration and is an
ordinary identifier elsewhere. `PRIVATE`, `PUBLIC`, and
`EXPORT` are reserved keywords: they declare the visibility
tier and cannot name a variable, parameter, field, function,
or type. `ANNOTATIONS`, `DO`, `NOTHING`, `EMPTY`, and `STRING`
are reserved keywords: they introduce the annotations block,
the `DO NOTHING` statement, and the typed empty forms
(`EMPTY STRING`, `EMPTY ARRAY OF T`, `EMPTY MAP OF K TO V`,
`EMPTY SET OF T`). `STRING` is distinct from the primitive
type name `string`, which stays lowercase with `integer`,
`float`, `boolean`, `character`, and `void`: primitive types
are not keywords. The empty string literal is not written
with quotes; `EMPTY STRING` is the empty string. The words
`RETURNS` and `CONSTANT` are contextual: `RETURNS` introduces a
return type after a parameter list, and `CONSTANT` introduces a
constant declaration after a visibility; elsewhere each remains
an ordinary identifier. The words `CLASS`, `STATIC`, `PROPERTY`,
`CONSTRUCTOR`, `SHARED`, and `DYNAMIC` are contextual. `CLASS` is
special only in declaration position, `STATIC`, `PROPERTY`, and
`CONSTRUCTOR` only where a class member is expected, `SHARED` only
in type position before `ARRAY`, `Map`, `Set`, or `DYNAMIC`, and
`DYNAMIC` only in type position after `SHARED` and before a trait
name; elsewhere each remains an ordinary identifier,
so existing identifiers with those names keep working. See
[Classes](classes.md) and [Traits](traits.md).

## Literals

Integer literals are decimal. A sized literal carries an adjacent
suffix: `42i32`, `42u32`, `42u64`, `1.5f32`, `2f32`. A plain literal
is always `integer` or `float`, even where a sized type is annotated,
so `IMMUTABLE VALUE VARIABLE x: i32 = 1` is a type error and `IMMUTABLE VALUE VARIABLE x: i32 = 1i32` is
required. Any other adjacent suffix is a diagnostic. A suffixed
literal outside its type range is a diagnostic, except the signed
minima written with a leading `-`: `-2147483648i32` and
`-9223372036854775808`.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE answer: i32 = 40i32 + 2i32
    IMMUTABLE VALUE VARIABLE biggest: u64 = 18446744073709551615u64

    print(answer)
    print(biggest)
    print(biggest.wrapping_add(1u64))
    print(0.1f32 + 0.2f32)
END FUNCTION main
```

**Results**

```text
42
18446744073709551615
0
0.300000012
```

A float literal is decimal, with a fractional part, an exponent, or
both, and rounds to the nearest value of its type: binary64 for a
plain literal, binary32 for the `f32` suffix. The suffix alone fixes
the type, so an annotation never widens or narrows a literal:
`IMMUTABLE VALUE VARIABLE x: f32 = 1e39` is a type error because
`1e39` is a `float`, and `1e39f32` is out of range in every context.
A literal whose magnitude would round to infinity is a compile-time
diagnostic (`E0106`), never a silent infinity. The largest finite
spellings are `1.7976931348623157e308` for `float` and
`3.4028235e38f32` for `f32`; a spelling slightly above the largest
finite value still rounds to it and is accepted, as in
`1.7976931348623158e308`. At the small end, subnormal results are
kept (`5e-324` is the smallest positive `float`, `1.4e-45f32` the
smallest positive `f32`), and a magnitude below half the smallest
subnormal rounds to zero, so `1e-400` and `1e-50f32` are both zero.
A zero mantissa is zero at any exponent: `0e999999` is `0.0`.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(1.7976931348623157e308 EQUAL 1.7976931348623158e308)
    print(5e-324 GREATER THAN 0.0)
    print(1e-400 EQUAL 0.0)
    print(3.4028235e38f32 GREATER THAN 1e38f32)
    print(1.4e-45f32 GREATER THAN 0f32)
END FUNCTION main
```

**Results**

```text
true
true
true
true
true
```

```freya compile-error
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(1e309)
END FUNCTION main
```

**Error**

```text
float literal is out of range
```

String literals are double-quoted and support the escapes `\n`,
`\t`, `\r`, `\\`, `\"`, `\'`, `\0`, and `\u{...}` with a hex Unicode
scalar value; surrogates and values above U+10FFFF are diagnostics.
A literal newline of any form (LF, CRLF, or CR) cannot appear in a
string or `character` literal, and a backslash at the end of a line is
not a line continuation; write `\n` or `\r` for those characters
as data. A `character` literal is single-quoted and holds exactly one
scalar value: `'a'`, `'\n'`, `'\u{1F600}'`. Boolean literals are
`TRUE` and `FALSE`.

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
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE name: string = "freya"
    IMMUTABLE VALUE VARIABLE n: integer = 42

    print("hello, {name}! n={n + 1}")
    print("{{literal} brace")
    print("{42:5}|{3.14159:.2}")
END FUNCTION main
```

**Results**

```text
hello, freya! n=43
{literal} brace
   42|3.14
```

## Operators as tokens

The `?` token is not an operator; in an expression it is a
parse error, because propagation is spelled
`f() OTHERWISE ERROR` and the conditional is spelled
`CHOOSE a WHEN cond OTHERWISE b`. `CHOOSE` and `WHEN` are
reserved keywords. The words `CASE`, `OTHERWISE`, `ERROR`, and
`ABSENT` are contextual: they keep working as ordinary identifiers
outside the positions that introduce them. The full operator
table is in [Expressions](expressions.md#operator-precedence).

---

Previous: [Modules and the standard library](../guide/modules-and-stdlib.md) | Next: [Types](types.md)
