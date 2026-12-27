# Expressions

## Grammar

```text
expr        = conditional ;
conditional = or-expr [ "?" expr ":" expr ] ;
or-expr     = and-expr { "or" and-expr } ;
and-expr    = equality { "and" equality } ;
equality    = comparison { ( "==" | "!=" ) comparison } ;
comparison  = range-expr { ( "<" | "<=" | ">" | ">=" | "in"
              | "not" "in" ) range-expr } ;
range-expr  = bitwise-or [ ( ".." | "..=" ) bitwise-or ] ;
bitwise-or  = bitwise-xor { "|" bitwise-xor } ;
bitwise-xor = bitwise-and { "^" bitwise-and } ;
bitwise-and = shift { "&" shift } ;
shift       = additive { ( "<<" | ">>" ) additive } ;
additive    = multiplicative { ( "+" | "-" ) multiplicative } ;
multiplicative = power { ( "*" | "/" | "%" | "div" ) power } ;
power       = unary [ "**" power ] ;
unary       = ( "-" | "+" | "~" | "not" | "await" | "unsafe" )
              unary | postfix ;
postfix     = primary { "(" [ args ] ")" | "[" expr "]"
              | "[" [ expr ] ".." [ expr ] "]" | "." ident
              | "." integer-literal
              | "." ident [ type-args ] "(" [ args ] ")" } ;
primary     = integer-literal | float-literal | string-literal
            | character-literal | "true" | "false" | ident
            | "new" ident { "::" ident } [ type-args ]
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
            | "match" expr "{" match-arm { "," match-arm } "}"
            | "[" [ expr { "," expr } ] "]"
            | anonymous-function
            | ident "!" macro-delimited
            | ident "." ident "!" macro-delimited
            | "(" expr ")"
            | "(" expr "," [ expr { "," expr } [ "," ] ] ")" ;
match-arm   = "case" pattern [ "if" expr ] "=>" expr ;
anonymous-function
            = [ "asynchronous" | "generator" ] "anonymous" "function"
              [ capture-list ] "(" [ params ] ")" "returns" type
              ( "=>" expr | ":" block "end" ) ;
capture-list
            = "[" "capture" [ ident { "," ident } [ "," ] ] "]"
            | "[" "auto" "capture" "]" ;
macro-delimited = "(" tokens ")" | "[" tokens "]"
            | "{" tokens "}" ;
args        = arg { "," arg } ;
arg         = [ ident ":" ] expr ;
```

A call or constructor expression may carry explicit type arguments
between the name and the opening parenthesis, as in
`identity<integer>(42)` and `new Box<integer>(value: 1)`. A
constructor expression is `new
Type(args)`, with explicit type arguments for a generic type (`new
Box<integer>(7)`) and a module qualifier for an imported type (`new
math::Counter("main")`). For a class with a constructor it calls the
constructor; for a structure, or a class without one, positional arguments
fill fields in declaration order and named arguments fill fields by
name. The `::` form is a static call or an enumeration variant:
`Counter::starting_at(3)`, `shapes::Shape::Circle(1.5)`. The removed
`Counter::new(...)` spelling is diagnosed with a suggestion to write
`new Counter(...)`. Map and set literals carry their type arguments
before the brace: `Map<string, integer> { "a": 1 }`, `Set<integer> { 1,
2 }`, and the empty forms `Map<string, integer> {}` and `Set<integer>
{}`. The angle brackets are recognized as type arguments only when the
closing `>` is followed by `(` or `{`; otherwise `<` and `>` are
comparison operators, so `a < b > c` remains a comparison.

## Operator precedence

Loosest to tightest:

| Precedence | Operators | Associativity |
| --- | --- | --- |
| 1 | `cond ? a : b` | right |
| 2 | `or` | left |
| 3 | `and` | left |
| 4 | `==` `!=` | left |
| 5 | `<` `<=` `>` `>=` `in` `not in` | left |
| 6 | `..` `..=` (range) | non-associative |
| 7 | `\|` | left |
| 8 | `^` | left |
| 9 | `&` | left |
| 10 | `<<` `>>` | left |
| 11 | `+` `-` | left |
| 12 | `*` `/` `%` `div` | left |
| 13 | `**` | right |
| 14 | unary `-` `+` `~` `not` | right |
| 15 | call, index, slice, field, tuple index, method call, `?` propagation | left |

Range binds tighter than membership and equality, so `3 in 1..4`
and `r == 2..5` group the range first. Exponent binds tighter than
a leading unary sign: `-2 ** 2` is `-(2 ** 2)` = -4, `(-2) ** 2`
is 4, `2 ** -2` is allowed for float, and `2 ** 3 ** 2` is
`2 ** (3 ** 2)`. `and`, `or`, and the conditional short-circuit:
only the selected branch of `cond ? a : b` evaluates. The
conditional branches must have the same type and the condition must
be `boolean`. In a context already ending with a colon, the
conditional colon is consumed first: `if cond ? a : b:` needs both
colons.

```freya run
private function main() returns void:
    print(2 + 3 * 4)
    print(2 ** 3 ** 2)
    print(true or false and false)
    print(3 in 1..4)
    print(false ? 1 / 0 : 42)
end
// output:
// 14
// 512
// true
// true
// 42
```

## Operator semantics

- Arithmetic `+ - * / ** div` requires two operands of the same
  numeric type. `+` also concatenates two strings and a string with
  a character; `*` repeats a string by an `integer`, in either order. A
  negative repeat count is a runtime error, as is a result over
  64 MiB. `%` requires two integers of the same type.
- Bitwise `& | ^ ~` and shifts `<< >>` require integer operands of
  the same type and operate on the two's-complement bit pattern.
  The shift count is an `integer` or the same type and must satisfy
  `0 <= count < width`; a negative or oversized count is a runtime
  error. Left shift discards bits shifted out. Right shift is
  arithmetic for signed types and logical for unsigned types, so
  `-16 >> 2` is -4.
- `**` requires two `integer` or two `float` operands. Integer power is
  checked: overflow is a runtime error, a negative exponent is a
  runtime error (use float power for fractional results), and
  `0 ** 0` is 1. Float power follows C `pow`, so results may be
  infinite or NaN.
- - Integer division truncates toward zero; `div` floors, for `integer`
  and `float`: `-7 div 2` is -4. `div` is a contextual infix keyword, an
  ordinary identifier outside infix position, and has no
  compound-assignment form; write `x = x div 2`. `%` is the truncating
  remainder: `-7 % 2` is -1. A zero divisor is a runtime error.
- `and`, `or`, and `not` require `boolean` operands. Conditions must
  be `boolean`.
- `in` tests membership: element in array (the element type must
  match and support equality), substring or `character` in string (the
  empty substring is always found), `integer` in range, key in map, and
  element in set. `not in` negates. The result is `boolean`.
- `start..end` is a `range` value (end exclusive) and `start..=end`
  includes the end. Bounds are `integer`. `len(range)` is the element
  count, zero for an empty range, saturating at the maximum `integer`.
  Ranges support equality and membership and are iterable.

```freya run
private function main() returns void:
    print(6 & 3)
    print(1 << 10)
    print(-16 >> 2)
    print("ab" * 3)
    variable span: range = 2..=5
    print(len(span))
    print(5 in span)
    print(span == 2..=5)
end
// output:
// 2
// 1024
// -4
// ababab
// 4
// true
// true
```

## Indexing and slicing

Array indexing is bounds-checked. String indexing `s[i]` returns
the `character` at codepoint `i`, bounds-checked; indexing scans from
the start, so it is O(n), while iteration and `characters()` are linear.
Map indexing `m[key]` returns the value and is a runtime error when
the key is absent; `get` is the explicit optional form.

Slicing `a[start..end]`, `a[start..]`, `a[..end]`, and `a[..]`
copies a subarray or substring. Bounds are explicit errors, never
clamped: `0 <= start <= end <= len` must hold or the slice is a
runtime error. String slice bounds count codepoints.

```freya run
private function main() returns void:
    variable xs: integer[] = [1, 2, 3, 4]
    print(xs[1..3][0])
    print(xs[2..].sum())
    print("hello"[1..4])
    print("hello"[..2])
end
// output:
// 2
// 7
// ell
// he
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
variadic (`values: integer...`), collecting trailing positional
arguments into an array. It cannot itself have a default and cannot
be passed by name.

## Match expressions

`match` as an expression takes `case pattern => value` arms over a
scrutinee of any type. Patterns nest: variant patterns, tuple
patterns, structure patterns, literal patterns, integer range
patterns, binding patterns, at-patterns (`name @ pattern`), and
`_`. An arm may carry a guard, `case pattern if condition =>
value`, checked with the pattern bindings in scope. Matching is
exhaustive and unreachable arms are type errors. All arms must
have the same type. The statement form takes `case pattern =>
expression` inline arms and `case pattern:` block arms ending in
`end`. The full pattern rules are in
[Declarations](declarations.md#patterns).

## Propagation

`expr otherwise error` has the `Success` type of a `Result<T, E>`
operand. On `Failure(error)` the enclosing function returns
immediately with that `Failure(error)` unchanged; there is no
implicit error conversion. The enclosing function or anonymous
function must return `Result<U, E>` with the same error type `E`;
any other return type is a compile error naming both error types.
`expr otherwise absent` is the `Option` form: its type is the
`Some` type, and on `None` the enclosing function returns `None`
immediately, so it must return an `Option` type. An `asynchronous`
function returning `Future<Result<T, E>>` propagates the `Failure`
as the future value, so `await fetch() otherwise error` works
inside it.

In a `void`-returning function, including `main`, both forms are
an explicit panic boundary instead: `Failure(error)` becomes a
runtime error carrying the error value at that point, and `None`
becomes a runtime error naming the absent value. A generator
returns `Iterator<T>`, which is neither a `Result`, an `Option`,
nor `void`, so `otherwise` inside a generator body is a compile
error; a nested anonymous function is judged on its own return
type.

An `otherwise` expression has the lowest expression precedence.
It may end a whole initializer, assignment, return, condition,
iterable, yield, match arm value, anonymous-function expression
body, defer expression, or expression statement. Inside a larger
expression it requires an intermediate variable, and the parser
diagnostic says so. As a statement, `handle() otherwise error`
discards the `Success` value explicitly, including the void
success of a `Result<void, E>` constructed with `Success()`. The
early return releases locals and operand temporaries and performs
`mutable variable self` write-back exactly like an explicit
`return`.

A `Result` value is must-use: discarding one in an expression
statement, or binding one and never reading the binding, is a
compile error. Binding it and matching it later is the explicit
deferred path. `Option` is not must-use.

## Await, unsafe, and macro invocation

`await expr` is a unary operator, valid only inside an asynchronous
function or anonymous function; its operand is a
`Future<T>` or `Task<T>`
and its type is `T`. `unsafe expr` marks the FFI boundary: an
foreign call, an unsafe function call, or an `ffi` pointer
operation is a type error outside it, and the expression itself has the operand's type.
A macro invocation `name!(...)` (or through a bound module
name, `alias::name!(...)` or `crate::module::name!(...)`) is
expanded before name resolution; macros also expand in
statement, item, type, and pattern position. See [Asynchronous and await](../guide/asynchronous.md),
[FFI and embedding](../guide/ffi-and-embedding.md), and
[Macros](../guide/macros.md).

## Deliberately absent operators

- Identity `is`: there is no separate identity operator.
  `==` and `!=` compare place identity when at least one
  operand is a reference place; see
  [Memory and sharing](memory.md#reference-binding).
- Chained comparisons (`1 < x < 10`): write `1 < x and x < 10`.
- Elvis and null-coalescing (`?:`, `??`): there is no null;
  `Option` with `match` is the explicit form.
- Spaceship comparison (`<=>`): no ordering type exists to return.
- Unsigned or logical right shift (`>>>`) for `integer`: the arithmetic
  shift is the one shift. Unsigned types shift logically with `>>`.
- Compound assignment as an expression: assignment is a statement,
  keeping side effects explicit. Operator overloading exists only
  through the builtin traits; there are no user-defined operators.

---

Previous: [Types](types.md) | Next: [Statements](statements.md)
