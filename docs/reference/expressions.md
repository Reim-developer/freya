# Expressions

## Grammar

```text
expr        = conditional ;
conditional = "CHOOSE" or-expr "WHEN" or-expr
              "OTHERWISE" or-expr | or-expr ;
or-expr     = and-expr { "OR" and-expr } ;
and-expr    = equality { "AND" equality } ;
equality    = comparison { ( "EQUAL" | "NOT EQUAL"
              | "IDENTICAL TO" | "NOT IDENTICAL TO" )
              comparison } ;
comparison  = range-expr { ( "LESS THAN"
              | "LESS THAN OR EQUAL" | "GREATER THAN"
              | "GREATER THAN OR EQUAL" | "IN"
              | "NOT IN" ) range-expr } ;
range-expr  = bitwise-or [ ( ".." | "..=" ) bitwise-or ] ;
bitwise-or  = bitwise-xor { "|" bitwise-xor } ;
bitwise-xor = bitwise-and { "^" bitwise-and } ;
bitwise-and = shift { "&" shift } ;
shift       = additive { ( "<<" | ">>" ) additive } ;
additive    = multiplicative { ( "+" | "-" ) multiplicative } ;
multiplicative = power { ( "*" | "/" | "%" | "DIV" ) power } ;
power       = unary [ "**" power ] ;
unary       = ( "-" | "+" | "~" | "NOT" | "AWAIT" | "UNSAFE" )
              unary | postfix ;
postfix     = primary { "(" [ args ] ")"
              | "AT" expr
              | "AT" [ expr ] ".." [ expr ]
              | "." ident | "." integer-literal
              | "." ident [ type-args ] "(" [ args ] ")" } ;
primary     = integer-literal | float-literal | string-literal
            | character-literal | "TRUE" | "FALSE" | ident
            | "NEW" ident { "::" ident } [ type-args ]
              "(" [ args ] ")"
            | ident "." ident [ type-args ]
            | ident [ type-args ] "::" ident [ "(" [ args ] ")" ]
            | ident "." ident [ type-args ] "::" ident
              [ "(" [ args ] ")" ]
            | "Some" [ type-args ] "(" expr ")"
            | "None" [ type-args ] [ "(" ")" ]
            | "Success" [ type-args ] "(" [ expr ] ")"
            | "Failure" [ type-args ] "(" expr ")"
            | "Map" type-args "{" [ expr ":" expr
              { "," expr ":" expr } ] "}"
            | "Set" type-args "{" [ expr { "," expr } ] "}"
            | "MATCH" expr "{" match-arm { "," match-arm } "}"
            | "ARRAY" [ expr { "," expr } ] "END"
            | anonymous-function
            | "(" expr ")"
            | "(" expr "," [ expr { "," expr } [ "," ] ] ")" ;
match-arm   = "CASE" pattern [ "IF" expr ] "THEN" expr ;
anonymous-function
            = [ "ASYNCHRONOUS" | "GENERATOR" ] "ANONYMOUS"
              "FUNCTION" [ capture-list ]
              "(" [ params ] ")" "RETURNS" mode type
              ( "THEN" expr | ":" block "END" ) ;
capture-list
            = "CAPTURE" capture { "," capture } ;
capture     = mode ident ;
type-args   = "OF" type { ( "AND" | "TO" ) type } ;
args        = arg { "," arg } ;
arg         = [ ident ":" ] expr ;
```

A call or constructor expression may carry explicit type arguments
between the name and the opening parenthesis, as in
`identity OF integer(42)` and `NEW Box OF integer(value: 1)`. A
constructor expression is `NEW
Type(args)`, with explicit type arguments for a generic type (`NEW
Box OF integer(7)`) and a module qualifier for an imported type (`NEW
math::Counter("main")`). For a class with a constructor it calls the
constructor; for a structure, or a class without one, positional arguments
fill fields in declaration order and named arguments fill fields by
name. A field that declares an initializer may be omitted only when
every supplied argument is named; positional construction supplies
every field. See [Classes](classes.md#constructor). The `::` form is a static call or an enumeration variant:
`Counter::starting_at(3)`, `shapes::Shape::Circle(1.5)`. Map and set literals carry their type arguments
before the brace: `Map OF string TO integer { "a": 1 }`, `Set OF integer { 1,
2 }`, and the empty forms `Map OF string TO integer {}` and `Set OF integer
{}`. Typed empties name their type in the form itself:
`EMPTY STRING` is the empty string (the quoted empty
literal is an error), `EMPTY ARRAY OF integer`,
`EMPTY MAP OF string TO integer`, and `EMPTY SET OF string`
are empty collections with explicit element types, usable
without an annotation. Non-empty string literals are
unchanged.

## Operator precedence

Loosest to tightest:

| Precedence | Operators | Associativity |
| --- | --- | --- |
| 1 | `CHOOSE a WHEN cond OTHERWISE b` | non-associative |
| 2 | `OR` | left |
| 3 | `AND` | left |
| 4 | `EQUAL` `NOT EQUAL` | left |
| 5 | `LESS THAN` `LESS THAN OR EQUAL` `GREATER THAN` `GREATER THAN OR EQUAL` `IN` `NOT IN` | left |
| 6 | `..` `..=` (range), `AS` conversion | range non-associative, `AS` left |
| 7 | `\|` | left |
| 8 | `^` | left |
| 9 | `&` | left |
| 10 | `<<` `>>` | left |
| 11 | `+` `-` | left |
| 12 | `*` `/` `%` `DIV` | left |
| 13 | `**` | right |
| 14 | unary `-` `+` `~` `NOT` | right |
| 15 | call, `AT` index and slice, field, tuple index, method call | left |

Range binds tighter than membership and equality, so `3 in 1..4`
and `r EQUAL 2..5` group the range first. `AS` binds looser than
addition and tighter than comparison, so `a + b AS float`
converts the sum and `x AS float EQUAL y` compares the converted
value; conversions chain left to right, and a method call on a
converted value groups the conversion in parentheses, as in
`(value AS SHARED DYNAMIC Show).show()`. Exponent binds tighter than
a leading unary sign: `-2 ** 2` is `-(2 ** 2)` = -4, `(-2) ** 2`
is 4, `2 ** -2` is allowed for float, and `2 ** 3 ** 2` is
`2 ** (3 ** 2)`. `AND`, `OR`, and the conditional short-circuit:
only the selected branch of
`CHOOSE a WHEN cond OTHERWISE b` evaluates: `a` when `cond`
holds, `b` otherwise. The branches must have the same type and
the condition must be `boolean`. Each part is a plain
expression, so a nested conditional groups in parentheses:
`CHOOSE a WHEN cond OTHERWISE (CHOOSE b WHEN other OTHERWISE c)`.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(2 + 3 * 4)
    print(2 ** 3 ** 2)
    print(TRUE OR FALSE AND FALSE)
    print(3 IN 1..4)
    print(CHOOSE 1 / 0 WHEN FALSE OTHERWISE 42)
END FUNCTION main
```

**Results**

```text
14
512
true
true
42
```

## Operator semantics

- Arithmetic `+ - * / ** DIV` requires two operands of the same
  numeric type. `+` also concatenates two strings and a string with
  a character; `*` repeats a string by an `integer`, in either order. A
  negative repeat count is a runtime error, as is a result over
  64 MiB. `%` requires two integers of the same type.
- Bitwise `& | ^ ~` and shifts `<< >>` require integer operands of
  the same type and operate on the two's-complement bit pattern.
  The shift count is an `integer` or the same type and must satisfy
  `0 LESS THAN OR EQUAL count` and `count LESS THAN width`; a negative or oversized count is a runtime
  error. Left shift discards bits shifted out. Right shift is
  arithmetic for signed types and logical for unsigned types, so
  `-16 >> 2` is -4.
- `**` requires two `integer` or two `float` operands. Integer power is
  checked: overflow is a runtime error, a negative exponent is a
  runtime error (use float power for fractional results), and
  `0 ** 0` is 1. Float power follows C `pow`, so results may be
  infinite or NaN.
- Integer division truncates toward zero; `DIV` floors, for `integer`
  and `float`: `-7 DIV 2` is -4. `DIV` is a contextual infix keyword, an
  ordinary identifier outside infix position; write
  `BIND x DIV 2 TO x` to update a binding. `%` is the truncating
  remainder: `-7 % 2` is -1. A zero divisor is a runtime error.
- `AND`, `OR`, and `NOT` require `boolean` operands. Conditions must
  be `boolean`.
- `IN` tests membership: element in array (the element type must
  match and support equality), substring or `character` in string (the
  empty substring is always found), `integer` in range, key in map, and
  element in set. `NOT IN` negates. The result is `boolean`.
- `start..end` is a `range` value (end exclusive) and `start..=END`
  includes the end. Bounds are `integer`. `len(range)` is the element
  count, zero for an empty range, saturating at the maximum `integer`.
  Ranges support equality and membership and are iterable.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(6 & 3)
    print(1 << 10)
    print(-16 >> 2)
    print("ab" * 3)

    IMMUTABLE VALUE VARIABLE span: range = 2..=5

    print(len(span))
    print(5 IN span)
    print(span EQUAL 2..=5)
END FUNCTION main
```

**Results**

```text
2
1024
-4
ababab
4
true
true
```

## Indexing and slicing

Array indexing `xs AT i` is bounds-checked. String indexing `s AT i` returns
the `character` at codepoint `i`, bounds-checked; indexing scans from
the start, so it is O(n), while iteration and `characters()` are linear.
Map indexing `m AT key` returns the value and is a runtime error when
the key is absent; `get` is the explicit optional form.

Slicing `a AT start..end`, `a AT start..`, and `a AT ..end`
copies a subarray or substring. Bounds are explicit errors, never
clamped: the start and end must lie within the length, in order,
or the slice is a runtime error. String slice bounds count codepoints.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2, 3, 4 END

    print(xs AT 1..3 AT 0)
    print((xs AT 2..).sum())
    print("hello" AT 1..4)
    print("hello" AT ..2)
END FUNCTION main
```

**Results**

```text
2
7
ell
he
```

## Calls and evaluation order

Arguments evaluate in parameter order, regardless of the order
named arguments are written in. Assignment evaluates the value
first, then index expressions left to right. Field-construction
arguments evaluate in source order. Compound assignment evaluates target
index expressions exactly once, left to right, then the right-hand
side, then loads the current target value, applies the operator,
and stores through the same path.

Named arguments require a named function or an implement method, whose
parameter names are known. Builtins, core methods, enumeration variants,
function fields, and function values reject named arguments; pass
positionally. A parameter may declare a literal default; defaults
must come after every required parameter. The last parameter may be
variadic (`IMMUTABLE VALUE values: integer...`), collecting trailing positional
arguments into an array. It cannot itself have a default and cannot
be passed by name.

## Match expressions

`MATCH` as an expression takes `CASE IMMUTABLE VALUE pattern THEN value` arms over a
scrutinee of any type. Patterns nest: variant patterns, tuple
patterns, structure patterns, literal patterns, integer range
patterns, binding patterns, at-patterns (`name @ pattern`), and
`_`. An arm may carry a guard, `CASE IMMUTABLE VALUE pattern IF condition THEN
value`, checked with the pattern bindings in scope. Matching is
exhaustive and unreachable arms are type errors. All arms must
have the same type. The statement form takes `CASE IMMUTABLE VALUE pattern THEN
expression` inline arms and `CASE pattern:` block arms ending in
`END`. The full pattern rules are in
[Declarations](declarations.md#patterns).

## Propagation

`expr OTHERWISE ERROR` has the `Success` type of a `Result OF T AND E`
operand. On `Failure(error)` the enclosing function returns
immediately with that `Failure(error)` unchanged; there is no
implicit error conversion. The enclosing function or anonymous
function must return `Result OF U AND E` with the same error type `E`;
any other return type is a compile error naming both error types.
`expr OTHERWISE ABSENT` is the `Maybe` form: its type is the
`Some` type, and on `None` the enclosing function returns `None`
immediately, so it must return a `Maybe` type. An `ASYNCHRONOUS`
function returning `Future OF (Result OF T AND E)` propagates the `Failure`
as the future value, so `AWAIT fetch() OTHERWISE ERROR` works
inside it.

In a `void`-returning function, including `main`, both forms are
an explicit panic boundary instead: `Failure(error)` becomes a
runtime error carrying the error value at that point, and `None`
becomes a runtime error naming the absent value. A generator
returns `Iterator OF T`, which is neither a `Result`, a `Maybe`,
nor `void`, so `OTHERWISE` inside a generator body is a compile
error; a nested anonymous function is judged on its own return
type.

An `OTHERWISE` expression has the lowest expression precedence.
It may end a whole initializer, `BIND` statement, return, condition,
iterable, yield, match arm value, anonymous-function expression
body, defer expression, or expression statement. Inside a larger
expression it requires an intermediate variable, and the parser
diagnostic says so. As a statement, `handle() OTHERWISE ERROR`
discards the `Success` value explicitly, including the void
success of a `Result OF void AND E` constructed with `Success()`. The
early return releases locals and operand temporaries and performs
`MUTABLE VALUE SELF` write-back exactly like an explicit
`RETURN`.

A `Result` value is must-use: discarding one in an expression
statement, or binding one and never reading the binding, is a
compile error. Binding it and matching it later is the explicit
deferred path. `Maybe` is not must-use.

## Await and unsafe

`AWAIT EXPR` is a unary operator, valid only inside an asynchronous
function or anonymous function; its operand is a
`Future OF T` or `Task OF T`
and its type is `T`. `UNSAFE EXPR` marks the FFI boundary: an
foreign call, an unsafe function call, or an `ffi` pointer
operation is a type error outside it, and the expression itself has the operand's type.
See [Asynchronous and await](../guide/asynchronous.md) and
[FFI and embedding](../guide/ffi-and-embedding.md).

## Deliberately absent operators

- Identity `is`: there is no separate identity operator.
  `EQUAL` and `NOT EQUAL` compare place identity when at least one
  operand is a reference place; see
  [Memory and sharing](memory.md#reference-binding).
- Chained comparisons: write `1 LESS THAN x AND x LESS THAN 10`.
- Elvis and null-coalescing (`?:`, `??`): there is no null;
  `Maybe` with `MATCH` is the explicit form.
- Spaceship comparison (`LESS THAN OR EQUAL GREATER THAN`): no ordering type exists to return.
- Unsigned or logical right shift (`>>>`) for `integer`: the arithmetic
  shift is the one shift. Unsigned types shift logically with `>>`.
- Compound assignment as an expression: assignment is a statement,
  keeping side effects explicit. Operator overloading exists only
  through the builtin traits; there are no user-defined operators.

---

Previous: [Types](types.md) | Next: [Statements](statements.md)
