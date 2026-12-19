# freya grammar and typing rules

## Program structure

A program is a sequence of modules. The entry module is the file named
on the command line; it imports other modules with `import`. A module
is a sequence of imports and declarations. There are no top-level
statements. Execution starts at `main` in the entry module, which must
take no parameters and return `void` or `int`. An `int` result becomes
the process exit status. A `main` in an imported module is an ordinary
function, never an entry point.

```text
module      = { import | declaration | test-block } ;
import      = "import" string-literal "as" ident ;
declaration = [ "pub" ] ( function | generator-function | struct
            | enum | trait | alias | const )
            | impl ;
test-block  = "test" string-literal [ "skip" ] ":" block "end"
            | "setup" ":" block "end"
            | "teardown" ":" block "end" ;
generator-function = "generator" function ;
alias       = "type" ident "=" type ;
const       = "const" ident ":" type "=" [ "-" ] literal ;
function    = "function" ident [ type-params ]
              "(" [ params ] ")" "->" type ":" block "end" ;
type-params = "<" ident { "," ident } ">" ;
params      = param { "," param } ;
param       = [ "var" ] ident ":" type [ "..." ] [ "=" literal ] ;
struct      = "struct" ident [ type-params ] ":"
              { ident ":" type newline } "end" ;
enum        = "enum" ident [ type-params ] ":"
              { ident [ "(" type ")" ] newline } "end" ;
impl        = "impl" [ type-params ] type ":"
              { function } "end" ;
type        = base-type { "[" "]" } ;
tuple-type  = "(" type "," [ type { "," type } [ "," ] ] ")" ;
base-type   = "void" | "int" | "float" | "i32" | "u32" | "u64"
            | "f32" | "char" | "bool" | "string" | "range"
            | ident [ type-args ]
            | ident "." ident [ type-args ]
            | "fn" "(" [ type { "," type } ] ")" "->" type
            | "Iterator" "<" type ">"
            | "Map" "<" type "," type ">"
            | "Set" "<" type ">"
            | "(" type ")"
            | tuple-type ;
type-args   = "<" type { "," type } ">" ;
```

Test blocks are native tests, specified in
[testing.md](testing.md): `freya run`, `check`, and `disasm`
ignore them entirely, and `freya test` checks and runs the entry
file's blocks with no `main` required. The words `test`, `setup`,
`teardown`, and `skip` are recognized only in test-block position
and remain ordinary identifiers elsewhere.

Functions and structs are visible regardless of definition order
within their module. A struct must declare at least one field and must
not contain itself by value; containing itself through an array is
allowed.

A type alias is a non-generic name for another type, expanded during
checking; recursive aliases are an error. A constant has an `int`,
`float`, `bool`, or `string` type and a literal value (a leading `-`
is allowed on numeric literals); it is read like an immutable
variable and cannot be assigned or captured mutably. The names
`Option`, `Result`, `Pair`, `Iterator`, `Map`, `Set`, `JsonValue`,
`Some`, `None`, `Ok`, and `Err` are reserved for the builtin types
and variants below, as are the builtin trait names (`Add`, `Sub`,
`Mul`, `Div`, `Mod`, `Neg`, `Eq`, `Ord`, `Hash`) and the keywords
`generator` and `yield`. An array of functions needs parentheses, `(fn(int) -> int)[]`, because
`fn(int) -> int[]` is a function returning an array.

## Modules

```text
import "math.frey" as math

function main() -> void:
	print(math.add(1, 2))
end
```

- The import path is relative to the directory of the importing file
  and must end in `.frey`. Absolute paths are rejected. There are no
  search paths and no package manager.
- Declarations are private to their module by default. `pub function`,
  `pub struct`, `pub enum`, `pub type`, and `pub const` export a
  declaration, as are `pub generator function` and `pub trait`.
  Impl blocks are not exported as declarations; methods travel with the receiver type,
  so a `pub struct` iterator can be used by importing modules.
- Imported declarations are reached through the module alias:
  `math.add(1, 2)`, `math.Box<int>`, `math.Box<int> { value: 1 }`,
  `math.LIMIT`, `let f: math.IntFn = math.double`.
  Unqualified imported names do not leak into the importing module
  on their own.
- `use math.add` binds one imported declaration under its own name
  in this module; `use math.add as plus` binds it under a new name.
  Functions, structs, enums, type aliases, and constants can be
  bound. The target must be `pub` in its module (or itself
  re-exported, below); binding a private or unknown declaration is
  an error, as is a bound name colliding with a declaration, a
  module alias, or another use binding.
- `pub use math.add` also re-exports the declaration: modules
  importing this one reach it as `mid.add`, bind it with their own
  `use mid.add`, or re-export it again with `pub use mid.add`.
  Chains resolve to the defining declaration, so types and generic
  instantiations are identical however they were reached. A plain
  `use` does not re-export. Re-exporting a private declaration is
  an error: `pub use` cannot widen visibility.
- Each file is loaded and checked once, however many modules import
  it. Two aliases for the same file denote the same module, and its
  generic instantiations are shared.
- Import cycles are an error. The diagnostic names the cycle, for
  example `import cycle: a.frey -> b.frey -> a.frey` with full paths.
- A missing imported file, and a parse or type error in an imported
  module, are reported with that file's path and location. Any error
  in any module prevents execution.
- An import alias must not collide with a declaration in the importing
  module, and one module must not import the same alias twice.

## Generics

```text
struct Box<T>:
	value: T
end

function identity<T>(value: T) -> T:
	return value
end

function main() -> void:
	let b: Box<int> = Box<int> { value: 1 }
	print(identity<int>(b.value))
end
```

- A function or struct may declare type parameters in angle brackets
  after its name. Multiple type parameters are supported, as in
  `struct Duo<A, B>:`. Type arguments may nest:
  `Box<Box<int>>`, `identity<int[]>`, `Box<T>[]`.
- Type arguments are always explicit at call, construction, and
  annotation sites. There is no type argument inference: omitting the
  type arguments of a generic function or struct is a type error, and
  supplying type arguments to a non-generic declaration is a type
  error.
- A generic declaration is type-checked once, with its type parameters
  abstract. A value of bare type parameter type `T` may be assigned,
  passed, returned, and stored in arrays and struct fields. No other
  operation is available on `T`: arithmetic, equality, comparison,
  field access, indexing, `print`, `len`, and numeric conversion on a
  bare `T` are type errors unless a trait bound grants the
  operation; see Traits below. Operations also become available on
  concrete instantiations through ordinary typed code, for example
  by passing `Box<int>` to a function that reads its `int` field.
- A type parameter must not be declared twice, and must not shadow a
  builtin type, a struct type, or an enum type. `main` must not be
  generic. Generic enums and generic impl blocks follow the same
  rules: `enum Outcome<T>:`, `impl<T> Repeat<T>:`.
- Generic functions and structs are compiled by monomorphization:
  each distinct concrete instantiation becomes its own function or
  struct layout, named for example `identity<int>` or
  `math.Box<Box<int>>` in `freya disasm` output. Instantiations are
  deduplicated across call sites and across modules.
- Instantiation is bounded so that recursive generic expansion cannot
  hang or crash the compiler: at most 512 distinct instantiations per
  program, and type nesting depth at most 32. A definition such as
  `function f<T>(value: T) -> int:` calling `f<Box<T>>` exceeds the
  depth limit and is a compile-time error.
- Memory behavior is identical for generic containers: reference
  counting and cycle collection apply to `Box<Node[]>` exactly as to
  a hand-written struct.

## Statements

```text
block     = { statement } ;
statement = let | var | assign | compound | incdec | expr-stmt
          | if | while | for | match-stmt
          | "break" | "continue" | return | yield ;
yield     = "yield" expr ;
let       = "let" ident ":" type "=" expr
          | "let" "(" bindings ")" "=" expr ;
var       = "var" ident ":" type "=" expr
          | "var" "(" bindings ")" "=" expr ;
bindings  = binding { "," binding } [ "," ] ;
binding   = ident ":" type | "_" ;
assign    = target "=" expr ;
compound  = target compound-op expr ;
compound-op = "+=" | "-=" | "*=" | "/=" | "%=" | "&=" | "|=" | "^="
            | "<<=" | ">>=" | "**=" | "//=" ;
incdec    = ("++" | "--") target | target ("++" | "--") ;
target    = ident { "." ident | "[" expr "]" } ;
if        = "if" expr ":" block
            { "elif" expr ":" block }
            [ "else" ":" block ] "end" ;
while     = "while" expr ":" block "end" ;
for       = "for" ident ":" type "in" expr ":" block "end" ;
match-stmt = "match" expr ":"
             { pattern ":" block "end" } "end" ;
pattern   = "_" | ident [ "(" ( ident | "_" ) ")" ]
          | ident "::" ident [ "(" ( ident | "_" ) ")" ]
          | ident "." ident "::" ident [ "(" ( ident | "_" ) ")" ] ;
return    = "return" [ expr ] ;
```

Statements are terminated by a newline. An expression may continue on
the next line after a binary operator, `=`, inside `()`, `[]`, and
`{}`, or before a `.method` in a chain. Indentation carries no
meaning. Comments start with `#` and run
to the end of the line.

The `for` loop iterates arrays, strings, ranges, and user-defined
iterators; see the iterator protocol below. The loop variable is
immutable. `for i: int in 0..10:` binds `i` to 0 through 9, and
`0..=10` includes 10. Range bounds are evaluated once, before the
first iteration.

Compound assignment evaluates target index expressions exactly once,
left to right, then the right-hand side, then loads the current
target value, applies the operator, and stores through the same
path. `++` and `--` are statements only, in prefix or postfix form,
and step an `int` or `float` target by one; they are not expressions
and produce no value, so there is no pre/post value distinction to
learn. Plain assignment evaluates the value first, then index
expressions left to right.

## Expressions

```text
expr        = conditional ;
conditional = or-expr [ "?" expr ":" expr ] ;
or-expr     = and-expr { "or" and-expr } ;
and-expr    = equality { "and" equality } ;
equality    = comparison { ("==" | "!=") comparison } ;
comparison  = range-expr { ("<" | "<=" | ">" | ">=" | "in" | "not" "in")
              range-expr } ;
range-expr  = bitwise-or [ (".." | "..=") bitwise-or ] ;
bitwise-or  = bitwise-xor { "|" bitwise-xor } ;
bitwise-xor = bitwise-and { "^" bitwise-and } ;
bitwise-and = shift { "&" shift } ;
shift       = additive { ("<<" | ">>") additive } ;
additive    = multiplicative { ("+" | "-") multiplicative } ;
multiplicative = power { ("*" | "/" | "%" | "//") power } ;
power       = unary [ "**" power ] ;
unary       = ("-" | "+" | "~" | "not") unary | postfix ;
postfix     = primary { "(" [ args ] ")" | "[" expr "]"
              | "[" [ expr ] ".." [ expr ] "]" | "." ident
              | "." int-literal
              | "." ident [ type-args ] "(" [ args ] ")"
              | "?" } ;
primary     = int-literal | float-literal | string-literal
            | "true" | "false" | ident
            | ident [ type-args ] "{" field-inits "}"
            | ident "." ident [ type-args ]
            | ident "." ident [ type-args ] "{" field-inits "}"
            | ident "::" ident [ "(" expr ")" ]
            | ident "." ident "::" ident [ "(" expr ")" ]
            | "Some" [ type-args ] "(" expr ")"
            | "None" [ type-args ] [ "(" ")" ]
            | "match" expr "{" pattern "=>" expr
              { "," pattern "=>" expr } "}"
            | "[" [ expr { "," expr } ] "]"
            | lambda
            | "(" expr ")"
            | "(" expr "," [ expr { "," expr } [ "," ] ] ")" ;
lambda      = "fn" "(" [ params ] ")" "->" type
              ( "=>" expr | ":" block "end" )
            | "generator" "fn" "(" [ params ] ")" "->" type
              ":" block "end" ;
field-inits = ident ":" expr { "," ident ":" expr } ;
args        = arg { "," arg } ;
arg         = [ ident ":" ] expr ;
```

A call or struct literal may carry explicit type arguments between
the name and the opening parenthesis or brace, as in
`identity<int>(42)` and `Box<int> { value: 1 }`. The angle brackets
are recognized as type arguments only when the closing `>` is followed
by `(` or `{`; otherwise `<` and `>` are comparison operators, so
`a < b > c` remains a comparison.

Operator precedence, loosest to tightest:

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
| 12 | `*` `/` `%` `//` | left |
| 13 | `**` | right |
| 14 | unary `-` `+` `~` `not` | right |
| 15 | call, index, slice, field, tuple index, method call, `?` propagation | left |

Range binds tighter than membership and equality, so `3 in 1..4` and
`r == 2..5` group the range first. Exponent binds tighter than a
leading unary sign: `-2 ** 2` is `-(2 ** 2)` = -4, `(-2) ** 2` is 4,
`2 ** -2` is allowed for float, and `2 ** 3 ** 2` is `2 ** (3 ** 2)`.
`and`, `or`, and the conditional short-circuit: only the selected
branch of `cond ? a : b` evaluates. The conditional branches must
have the same type and the condition must be `bool`. In a context
already ending with a colon, the conditional colon is consumed
first: `if cond ? a : b:` needs both colons.

Operator semantics:

- Bitwise `& | ^ ~` and shifts `<< >>` require `int` operands and
  operate on the 64-bit two's-complement bit pattern. The shift
  count must satisfy `0 <= count < 64`; a negative or oversized
  count is a runtime error. Left shift discards bits shifted out.
  Right shift is arithmetic: the sign bit replicates, so
  `-16 >> 2` is -4.
- `**` requires two `int` or two `float` operands. Int power is
  checked: overflow is a runtime error, a negative exponent is a
  runtime error (use float power for fractional results), and
  `0 ** 0` is 1. Float power follows C `pow`, so results may be
  infinite or NaN.
- `//` is floor division for `int` and `float`: `-7 // 2` is -4.
  A zero divisor is a runtime error. `%` remains the truncating
  remainder: `-7 % 2` is -1.
- `*` with a string and an `int`, in either order, repeats the
  string. A negative count is a runtime error, as is a result over
  64 MiB.
- `in` tests membership: element in array (element type must match
  and support equality), substring or `char` in string (the empty
  substring is always found), and `int` in range. `not in` negates.
  The result is `bool`.
- Slicing `a[start..end]`, `a[start..]`, `a[..end]`, and `a[..]`
  copies a subarray or substring. Bounds are explicit errors, never
  clamped: `0 <= start <= end <= len` must hold or the slice is a
  runtime error. String slice bounds count codepoints. String
  indexing `s[i]` returns the `char` at codepoint `i`,
  bounds-checked; indexing scans from the start, so it is O(n),
  while iteration and `chars()` are linear.
- `start..end` is a `range` value (end exclusive) and `start..=end`
  includes the end. Bounds are `int`. `len(range)` is the element
  count, zero for an empty range, saturating at the maximum `int`.
  Ranges support equality and membership and are iterable.

String literals are double-quoted and support the escapes `\n`, `\t`,
`\r`, `\\`, `\"`, `\'`, `\0`, and `\u{...}` with a hex Unicode
scalar value (surrogates and values above U+10FFFF are
diagnostics). A `char` literal is single-quoted and holds exactly
one scalar value: `'a'`, `'\n'`, `'\u{1F600}'`.

Strings are always valid UTF-8, and `len` counts codepoints (not
bytes, and not grapheme clusters: a combining sequence counts each
scalar). A `char` is one scalar value. `int(c)` is the codepoint
and `char(n)` builds a char from an `int`, a runtime error when
`n` is not a scalar value. `string + char` and `char + string`
concatenate. Byte access is explicit: `s.byte_len()` counts bytes,
`s.bytes()` is the byte values as `int[]`, `s.byte_at(i)` is one
byte bounds-checked, `s.chars()` is the `char[]` of codepoints,
and `std.string_from_bytes(bytes)` validates and returns
`Result<string, string>`, with `Err("invalid UTF-8")` for invalid
bytes or values outside 0..255.

Invalid UTF-8 never enters a string silently. Source text must be
valid UTF-8. `std.read_file` returns `Err("path: invalid UTF-8")`
for invalid file content. `std.read_line`, `std.env`, and
`std.args` have no `Result` channel, so invalid UTF-8 there is a
runtime error naming the source.

Interpolation accepts a minimal format spec: `{expr:width}`,
`{expr:width.precision}`, and `{expr:.precision}`. Width pads with
spaces on the left to that many codepoints. Precision is decimal
places for `float` and `f32`, and a maximum codepoint count for
`string` and `char`; precision on other types is a type error.
Width and precision are at most 1000.

## Typing rules

- The whole program is type-checked before execution. Any type error
  prevents the program from running.
- Annotations are required on variables, parameters, fields, loop
  variables, and return types. There is no type inference, including
  no inference of generic type arguments.
- There is no implicit numeric conversion. `1 + 2.5` is a type error;
  write `float(1) + 2.5` or `1 + int(2.5)`. The same rule holds
  between sized types: `1i32 + 1` and `1f32 + 1.0` are type errors.
- Numeric types are `int` (signed 64-bit), `i32`, `u32`, `u64`,
  `float` (IEEE 754 binary64), and `f32` (binary32). Sized literals
  carry an adjacent suffix: `42i32`, `42u32`, `42u64`, `1.5f32`,
  `2f32`. A plain literal is always `int` or `float`, even where a
  sized type is annotated, so `let x: i32 = 1` is a type error and
  `let x: i32 = 1i32` is required. Any other adjacent suffix is a
  diagnostic. A suffixed literal outside its type range is a
  diagnostic, except the signed minima written with a leading `-`:
  `-2147483648i32` and `-9223372036854775808`.
- Conversions are explicit builtin calls: `int(x)`, `i32(x)`,
  `u32(x)`, `u64(x)`, `float(x)`, and `f32(x)` accept any numeric
  `x`. Integer targets are range-checked at runtime: an
  out-of-range value, NaN, or an infinity is a runtime error, never
  a wrap or a saturation. Float to integer truncates toward zero.
  `f32(x)` rounds to the nearest binary32 value.
- Integer arithmetic is checked for every integer type, including
  `int`: overflow in `+`, `-`, `*`, `**`, negation, `abs`, and the
  minimum divided by `-1` is a runtime error, as are division or
  modulo by zero. The explicit wrapping forms are the core methods
  `wrapping_add(other)`, `wrapping_sub(other)`, and
  `wrapping_mul(other)`, which reduce modulo 2^width. `f32`
  arithmetic is performed in binary32 and `float` arithmetic in
  binary64; float division by zero remains a runtime error.
- Unary `-` requires a signed integer or a float; negating an
  unsigned value is a type error. Shifts take an integer left
  operand and a count of type `int` or the same type; a count
  outside `0 <= count < width` is a runtime error. Right shift is
  arithmetic for signed types and logical for unsigned types.
  Bitwise operators require two integers of the same type.
- `void` is a real type, valid only as a function return type. A void
  function uses bare `return` or falls off the end. A non-void function
  must return a value of the declared type on every path.
- `let` bindings, loop variables, and parameters are immutable
  unless declared `var`. A `var` parameter is a mutable local copy.
  Assignment requires the target to start from a `var` variable.
  Strings are immutable: there is no assignment through a string
  index.
- Arithmetic `+ - * / ** //` requires two operands of the same
  numeric type. `+` also concatenates two strings and `*` repeats a
  string by an `int`. `%` requires two integers of the same type.
- Equality requires two values of the same type where the type is a
  scalar (`int`, `i32`, `u32`, `u64`, `float`, `f32`, `bool`,
  `string`), a `range`, or an enum whose variant payloads are all
  scalar. Arrays, structs, and enums with heap payloads have no
  equality.
- Comparison requires two operands of the same numeric type, or two
  strings, or two chars (by codepoint). String comparison is
  byte-wise lexicographic, which orders by codepoint for UTF-8.
- `and`, `or`, and `not` require `bool` operands. Conditions must be
  `bool`.
- Array literals take their element type from the annotation context,
  or from the first element. An empty array literal requires an
  annotation context.
- Struct literals must set every field exactly once, with matching
  types. Structs copy by value on assignment, argument passing, and
  return. Arrays are shared references.
- Builtins: `print` takes one numeric, `bool`, `char`, or `string`
  value and returns `void`; `len` takes a string, array, range,
  map, or set and returns `int`. `assert(condition)` and
  `assert(condition, message)` return `void` and raise a runtime error carrying the message when
  the condition is false. `assert_eq(actual, expected)` and
  `assert_ne(actual, expected)`, each with an optional message,
  compare structurally (scalars, strings, ranges, and arrays,
  tuples, enums, structs, maps, and sets built from them) and
  report expected and actual values on failure;
  `assert_true(condition)` and `assert_false(condition)`, also
  with an optional message, name the expected truth value. See
  [testing.md](testing.md). `abs`, `min`, and `max` take matching
  numeric values (`abs` takes one) and return the same type;
  `sqrt`, `floor`, and `ceil` take one `float` or `f32` and return
  the same type (`floor` and `ceil` return integral floats, not
  integers); `pow` takes two matching float values. `sqrt` of a
  negative value is a runtime error. Integer power remains the
  `**` operator. Sized integers print in decimal across their full
  range; `f32` prints with 9 significant digits and `float` with
  15, in both `print` and interpolation.
- Match patterns accept suffixed literals for every sized type.
  Range patterns accept `int`, `i32`, and `u32` values with bounds
  of the same type; `u64` and `f32` have literal patterns only.
- The baseline JIT compiles sized numeric types like every other
  type on every supported JIT platform (see [jit.md](jit.md));
  semantics are identical on the VM everywhere else.

## Enums, Option, and match

```text
enum Shape:
	Circle(float)
	Point
end

enum Outcome<T>:
	Ok(T)
	Err(string)
end
```

- A variant carries zero or one payload value. Construction is
  qualified: `Shape::Circle(1.5)`, `Shape::Point`,
  `Outcome<int>::Ok(7)`, and across modules `shapes.Shape::Circle(1.5)`
  for a `pub enum`. Generic type arguments are explicit, as with
  structs, except for the builtin `Option<T>` below.
- `Option<T>` is builtin with variants `Some(T)` and `None`, and
  `Result<T, E>` is builtin with variants `Ok(T)` and `Err(E)`.
  Construction is `Some(value)`, `None`, `Ok(value)`, and
  `Err(error)`; type arguments come from an annotated context
  (annotation, parameter, return, or field) or are written
  explicitly: `Some<int>(1)`, `None<int>()`,
  `Ok<int, string>(1)`. `Some(value)` also infers `T` from the
  payload with no context. Without a context and without explicit
  type arguments, `None`, `Ok`, and `Err` are type errors, because
  the missing type argument cannot be inferred.
- `Pair<A, B>` is a builtin generic struct with fields `first` and
  `second`. It is the element type of `enumerate` and `zip`.
- `match` is an expression with `=>` arms and a statement with
  colon/`end` arms, over a scrutinee of any type. Patterns nest:
  - variant patterns `Some(pattern)`, `None`, optionally qualified
    `Shape::Circle(pattern)` or `shapes.Shape::Circle(pattern)`;
    a payload variant written without parentheses discards the
    payload, and `Some(_)` discards it explicitly;
  - tuple patterns `(pattern, pattern)`, including the one-element
    form `(pattern,)`; a parenthesized pattern groups;
  - struct patterns `Point { x: pattern, y }`, where the shorthand
    `y` binds the field, and `Point { x: pattern, .. }` ignores
    the remaining fields; without `..` every field must be listed,
    and unknown or repeated fields are type errors; struct
    patterns take no type arguments, the scrutinee type determines
    the instantiation, and module structs qualify as
    `shapes.Point { .. }`;
  - literal patterns for `int`, `float`, `bool`, and `string`,
    including negative numbers, matched by equality (so `-0.0`
    matches `0.0`, and no literal matches NaN);
  - integer range patterns `1..5`, `1..=5`, `..5`, `..=5`, and
    `5..`, with optionally negative bounds; an empty range is a
    type error;
  - binding patterns: a bare name binds the matched value, and
    `name @ pattern` binds the whole value as well as the
    subpattern bindings; `_` matches anything and binds nothing.
    A bare name that is a variant of the scrutinee enum is a
    variant pattern, not a binding; rename the binding to shadow
    it. Bindings are immutable, each name binds at most once per
    pattern, and bindings may be captured by lambdas in the guard
    and arm. There are no or-patterns, array patterns, or
    constant patterns.
- An arm may carry a guard: `pattern if condition => value` or
  `pattern if condition:` in statement form. The guard is checked
  with the pattern bindings in scope and must be `bool`; it runs
  only after the pattern matches, and a false guard falls through
  to the next arm. A guarded arm contributes no coverage to
  exhaustiveness.
- Matching is exhaustive, checked by pattern-matrix usefulness
  over nested patterns, literals, and ranges: a match that does
  not cover every value is a type error naming a witness pattern,
  as in "match is not exhaustive: pattern `Some(None)` is not
  covered". An arm that can never match because earlier unguarded
  arms already cover it is an unreachable-arm type error, whether
  or not it has a guard. Match expression arms must all have the
  same type. A match statement returns on every path only when
  every arm returns.
- Enum values copy by value like structs; the payload is retained
  and released with the enum value. Cycles through an enum payload
  inside an array are collected like any other cycle.

## Default, named, and variadic arguments

```text
function greet(name: string = "world", punct: string = "!") -> string:
	return "hello, " + name + punct
end

function sum(values: int...) -> int:
	var total: int = 0
	for v: int in values:
		total += v
	end
	return total
end
```

- A parameter may declare a literal default: `name: string =
  "world"`. Defaults are literals only (`int`, `float`, `bool`,
  `string`, with a leading `-` on numbers), matching constants;
  there is no call-site expression to evaluate, so a default
  cannot observe caller state. Parameters with defaults must come
  after every required parameter. A required parameter after a
  defaulted one is a type error at the declaration.
- Callers may pass arguments by name: `greet(punct: "?")`,
  `greet(punct: ".", name: "tuple")`. Named arguments must come
  after all positional arguments. An unknown name, a parameter
  passed twice, and a missing required argument are type errors.
  Arguments evaluate in parameter order, regardless of the order
  named arguments are written in.
- The last parameter may be variadic: `values: int...` collects
  the trailing positional arguments into an `int[]` local named
  `values`. It may follow defaulted parameters, cannot itself
  have a default, and cannot be passed by name. There is no
  spread syntax: forwarding is explicit, element by element or by
  passing the collected array to a function value (below).
- Named arguments require a named function or an impl method,
  whose parameter names are known. Builtins, core methods, enum
  variants, function fields, and function values reject named
  arguments; pass positionally.
- A function used as a value takes every argument explicitly:
  defaults are not applied through a function value, so `greet`
  above has type `fn(string, string) -> string`. A variadic
  function value takes the collected array: `sum` has type
  `fn(int[]) -> int`.
- Lambda parameters cannot have defaults or be variadic, for the
  same reason: a lambda is only ever called through its value.
  `self` cannot have a default or be variadic. `main` still takes
  no parameters at all.

## Tuples and destructuring

```text
function divmod(a: int, b: int) -> (int, int):
	return (a / b, a % b)
end

function main() -> void:
	let pair: (int, string) = (42, "freya")
	print(pair.0)
	let (q: int, r: int) = divmod(17, 5)
	print(q + r)
end
```

- A tuple type is `(A, B)` with at least one element; a
  one-element tuple is written `(A,)` and `(a,)`. There is no
  zero-element tuple: `void` is that type. Parentheses without a
  comma group as before.
- Elements are read by numeric index: `pair.0`, `pair.1`. The
  index is a compile-time constant checked against the tuple
  arity; there are no named tuple fields and no dynamic tuple
  indexing. Nested indexes chain: `nested.0.1`.
- Tuples copy by value like structs. Assignment through an index
  (`point.0 = 10`, `point.1 += 20`) requires a `var` root, exactly
  like a struct field. An array of tuples is `(int, string)[]`.
- Destructuring binds every element at once:
  `let (q: int, r: int) = divmod(17, 5)`. Binding types are
  required and must match the element types; the binding count
  must equal the tuple arity. `_` discards an element and needs no
  type. `var` destructuring makes every named binding mutable.
  Destructuring is not nested: a binding is a name, not a pattern.
  The initializer evaluates once, before any binding is declared,
  so bindings cannot refer to each other.
- Tuple equality (`==`, `!=`) and array membership compare
  element-wise when every element type supports equality,
  recursively. Tuples have no ordering, arithmetic, or `print`
  form; print the elements.
- A struct must not contain itself by value through a tuple
  element, exactly as through a direct field.

## Error propagation with ?

```text
function parse_positive(text: string) -> Result<int, string>:
	let value: int = text.parse_int()?
	if value <= 0:
		return Err("not positive")
	end
	return Ok(value)
end
```

- Postfix `expr?` unwraps `Option<T>` to `T` or `Result<T, E>`
  to `T`. On `None` or `Err(error)` the enclosing function returns
  immediately with `None` or `Err(error)`; the error value is
  carried through unchanged. There is no implicit error
  conversion.
- The enclosing function (or lambda) must return `Option<U>` for
  an `Option` operand, or `Result<U, E>` with the same error type
  `E` for a `Result` operand. Any other combination, and `?` on a
  non-`Option`/`Result` value, is a type error. `U` need not equal
  `T`.
- `?` is written adjacent to its operand with no whitespace:
  `f()?`, `value?`. The conditional operator keeps whitespace
  before its `?`: `cond ? a : b`. Adjacency is what distinguishes
  the two; `cond? a : b` parses as propagation and is an error.
- `?` may appear anywhere an expression may, including
  mid-expression (`"prefix-" + maybe()? + "-suffix"`). The early
  return releases locals, operand temporaries, and performs
  `var self` write-back exactly like an explicit `return`.

## Methods, traits, and the iterator protocol

```text
struct Counter:
	current: int
	limit: int
end

impl Iterator<int> for Counter:
	function next(var self: Counter) -> Option<int>:
		if self.current >= self.limit:
			return None
		end
		let value: int = self.current
		self.current += 1
		return Some(value)
	end
end
```

- An `impl` block declares methods for a struct or enum receiver
  type. A method's first parameter is named `self` and has the
  receiver type. `self` is an immutable copy; `var self` is a
  mutable copy that is written back to the receiver variable when
  the method returns, so a `var self` method must be called on a
  mutable variable, not a temporary or a `let` binding. Method calls
  are `counter.next()`; generic methods take explicit type
  arguments, impl parameters first: `repeat.peek<string, int>(7)`.
- `for x: T in iterable:` accepts an array (element type is the
  array element type), a string (one `char` per codepoint), a
  range (`int`), or a user iterator:
  a struct or enum implementing the builtin trait `Iterator<T>`
  (a `next` method taking `var self` and returning `Option<T>`),
  or a value of abstract type bounded by `Iterator<T>`. An
  inherent `next` method alone does not make a type iterable. The
  declared loop variable type must equal `T`. A generic iterator
  takes its type arguments from the receiver instantiation; `next`
  must not declare its own type parameters.
- A named iterator variable advances in place through `var self`
  write-back, so after the loop it holds its final state. A
  temporary iterator is owned by the loop. `break`, `continue`, and
  `return` inside `for` release iterator and loop-variable state
  exactly as on normal exit.
- Mutation during iteration: the iterable value and its length are
  captured once before the first iteration. Array elements are read
  live, so assigning `xs[1]` during iteration is visible when that
  index is reached; reassigning the original variable does not
  affect the loop, and arrays cannot grow, so the length never
  changes under the loop. Strings are immutable. A user iterator's
  state is whatever its `next` method does.
- Method resolution order is inherent impl method, then trait
  method, then core method, then a struct field holding a function
  value, which is called with method-call syntax:
  `holder.callback(1)`. If two traits provide the same method name
  for a receiver, the call is ambiguous and is a type error; an
  inherent method of that name resolves the ambiguity by winning.

### Traits

```text
trait Show:
	function show(self: Self) -> string
	function label(self: Self) -> string:
		return "[" + self.show() + "]"
	end
end

impl Show for Vec:
	function show(self: Vec) -> string:
		return "vec"
	end
end

function describe<T: Show>(value: T) -> string:
	return value.label()
end
```

- A trait declares method signatures whose first parameter is
  `self: Self` or `var self: Self`. A signature without a body is a
  required method; a method with a body is a default method that
  an impl may override. Default methods are checked once against
  `Self` bounded by the trait itself, so they may call other
  methods of the same trait on `self` but not inherent methods of
  any concrete type. A trait may declare type parameters
  (`trait Convert<T>:`) and may be empty (a marker trait). Trait
  methods declare no type parameters of their own, and neither
  trait signatures nor trait impl methods take default or variadic
  parameters.
- `impl Trait for Type:` implements a trait for a struct or enum
  receiver; `impl<T: Show> Show for Box<T>:` implements it
  generically, with the receiver applying the impl parameters in
  order. The impl must provide every required method with exactly
  the trait signature (with `Self` replaced by the receiver and
  trait parameters by the impl trait arguments) and no method the
  trait does not declare. There is at most one impl of a given
  trait per receiver declaration, even with different trait
  arguments: a second impl is a duplicate-impl error, so a type
  cannot implement `Iterator<int>` and `Iterator<string>` at once.
  There is no orphan rule: an impl may live in any module, and the
  duplicate check is program-wide. A trait impl for a primitive
  type is an error; primitives already implement the builtin
  traits below.
- Bounds are written `T: Show`, combined with `+`
  (`T: Show + Add`), and may name a module trait (`T: show.Show`)
  or a generic trait (`I: Iterator<int>`). Bounds are allowed on
  function, struct, enum, impl, method, and trait type parameters.
  A bound is checked at every instantiation site: a generic call,
  a struct literal, an enum variant, a method call, and a type
  annotation naming a bounded struct or enum. Instantiating with
  a type that does not implement the trait is a bound-violation
  error naming the type and the bound. An abstract parameter
  satisfies a bound only when its own bounds include the same
  trait with equal trait arguments.
- Dispatch is static. A method call on a bounded `T` resolves at
  monomorphization to the concrete impl; there are no trait
  objects, so a trait name is not a type and `let x: Show` is a
  type error. There are no supertraits: a trait cannot require
  another trait, and bounds list each trait explicitly.
- The builtin traits are `Add`, `Sub`, `Mul`, `Div`, `Mod`
  (`add`/`sub`/`mul`/`div`/`mod(self, other) -> Self`), `Neg`
  (`neg(self) -> Self`), `Eq` (`eq(self, other) -> bool`), `Ord`
  (`cmp(self, other) -> int`, returning negative, zero, or
  positive), `Iterator<Item>` (`next(var self) -> Option<Item>`),
  and `Hash`, a marker bound for map keys and set elements whose
  `hash` method is not callable and which cannot be implemented.
  Their names are reserved and cannot be
  redeclared. Implementing them overloads the operators `+ - * /
  %`, unary `-`, `==` and `!=` (through `Eq`), `< <= > >=`
  (through `Ord.cmp` compared with zero), and the compound
  assignments `+= -= *= /= %=` for struct and enum receivers,
  including on a bounded abstract receiver. `++` and `--` are not
  overloaded. Builtin scalar, string, and range semantics keep
  precedence: trait operators apply only to struct, enum, and
  abstract receivers, so an `Eq` impl on a scalar-payload enum
  replaces the builtin enum equality.
- Primitive types implement the builtin traits as builtin impls:
  `int` and `float` implement `Add`, `Sub`, `Mul`, `Div`, `Neg`,
  `Eq`, and `Ord`, and `int` also `Mod`; `string` implements
  `Add`, `Eq`, and `Ord`; `bool` and `range` implement `Eq`. So
  `total<int>(2, 3)` satisfies a `T: Add` bound, and the trait
  methods are callable directly: `5.add(2)`, `5.cmp(3)`.

## Closures and function values

```text
function make_counter(start: int) -> fn() -> int:
	var count: int = start
	return fn() -> int:
		count += 1
		return count
	end
end
```

- A function type is `fn(param-types) -> return-type`. A lambda is
  `fn(params) -> type => expr` or `fn(params) -> type:` block `end`;
  parameter and return annotations are required, as everywhere.
  Lambda parameters may be `var` (a mutable local copy).
- A named function is a value of its function type:
  `let f: fn(int) -> int = double`. A generic function used as a
  value requires explicit type arguments: `identity<int>`. Calling
  a function value checks arity and argument types exactly like a
  named call. Function values can be stored in arrays, struct
  fields, and enum payloads, passed, and returned.
- Capture semantics are explicit. An immutable binding (`let`,
  parameter, loop variable, match binding) is captured by value:
  the closure holds a copy made at creation (for heap values, a
  retained reference to the same array or string). A `var` binding
  is captured through a shared cell: assignment inside the closure
  is visible in the enclosing scope and in every other closure
  capturing the same `var`, and assignment outside is visible
  inside. Nested lambdas capture through intermediate lambdas.
- A recursive closure is written through a `var`:
  `var fact: fn(int) -> int = fn(n: int) -> int => ... fact(n - 1)`.
  The cell exists before the closure is created.
- Closure environments are heap values under the same reference
  counting and cycle collection as arrays: a closure capturing an
  array that contains the closure forms a collectable cycle.

## Iterator adapters

Adapters are methods on arrays, strings, ranges, maps, sets,
`Iterator<T>`, and user iterators. Map adapters iterate
`(K, V)` entry tuples and set adapters iterate elements, both
over a snapshot taken when the adapter is created. The transforming adapters are lazy: they build an
`Iterator<T>` value and run no user code until a terminal operation
or `for` pulls elements.

| Method | Result | Meaning |
| --- | --- | --- |
| `map(fn(T) -> U)` | `Iterator<U>` | Apply the function per element. |
| `filter(fn(T) -> bool)` | `Iterator<T>` | Keep elements passing the predicate. |
| `take(int)` | `Iterator<T>` | At most that many elements; a negative count yields none. |
| `skip(int)` | `Iterator<T>` | Drop that many elements; a negative count drops none. |
| `enumerate()` | `Iterator<Pair<int, T>>` | Pair each element with its index from 0. |
| `zip(iterable)` | `Iterator<Pair<T, U>>` | Pair elements; stops at the shorter side. |
| `collect()` | `T[]` | Consume into a new array. |
| `count()` | `int` | Consume and count. |
| `sum()` | `int` or `float` | Consume and add; element type must be numeric. |
| `any(fn(T) -> bool)` | `bool` | Short-circuits on the first true. |
| `all(fn(T) -> bool)` | `bool` | Short-circuits on the first false. |
| `find(fn(T) -> bool)` | `Option<T>` | First matching element, short-circuiting. |
| `for_each(fn(T) -> void)` | `void` | Call per element. |
| `fold(init, fn(A, T) -> A)` | `A` | Left fold with an explicit initial value; `reduce` is an alias with the same signature. |

- Laziness is observable: the `map` function is not called until
  consumption, and `take` on an infinite user iterator terminates.
- An `Iterator<T>` value is a shared cursor. Aliasing it shares the
  position: consuming through one alias advances the other. A
  consumed iterator stays consumed; build a new adapter chain to
  iterate again.
- Source capture follows `for`: an array or string source and its
  length are captured when the adapter is built, elements are read
  live by index, and reassigning the source variable does not
  affect the adapter. A user-iterator source is copied into the
  adapter; advancing the adapter does not write back to the
  original variable, unlike direct `for` over a named iterator.
- `for x: T in iterator:` consumes an `Iterator<T>` directly.
  Adapter element types are inferred from the receiver and the
  closure types; there are no explicit type arguments on adapters.

## Generators

```text
generator function fibonacci() -> Iterator<int>:
	var a: int = 0
	var b: int = 1
	while true:
		yield a
		let next: int = a + b
		a = b
		b = next
	end
end

function main() -> void:
	print(fibonacci().take(7).sum())
end
```

- A generator is declared explicitly: `generator function` at the
  top level (optionally `pub`, and generic, with default, named, and
  variadic parameters like any function) or `generator fn` for a
  block lambda. It must return `Iterator<T>`; the `yield` operand
  must have type `T`. `yield` is a statement, not an expression,
  and is valid only directly in a generator body: a nested ordinary
  lambda cannot yield for its enclosing generator, and methods
  (inherent, trait, and default) cannot be generators. The words
  `generator` and `yield` are reserved.
- Calling a generator runs no body code. It packages the arguments
  (and, for a lambda, its captures, under the ordinary capture
  rules) into a lazy `Iterator<T>` value with the shared-cursor
  aliasing of every iterator. The body starts on the first pull and
  suspends at each `yield`, resuming after it on the next pull.
  Locals, loop state, and match state survive suspension exactly.
  Functions, closures, adapters, and other generators may be used
  freely inside the body; nested generators compose through `for`
  and the adapter terminals.
- Bare `return` or falling off the end ends iteration; returning a
  value is a type error. An exhausted generator stays exhausted:
  further pulls produce no elements. `?` cannot appear in a
  generator, because there is no `Option`/`Result` return to
  propagate through; match on the value instead.
- Dropping a suspended generator (scope exit, reassignment, early
  `break`, or a `take` adapter that stops pulling) releases its
  suspended locals deterministically when the last reference goes
  away. Suspended locals are ordinary heap-graph edges, so a cycle
  through generator locals (for example a local array holding the
  generator itself) is collected after the drop, exactly like any
  other cycle. While a generator is running its locals are VM
  stack roots and are never collected.
- A runtime error inside a generator propagates to the pull that
  resumed it, with the location inside the generator; elements
  already yielded stay yielded, and the generator is done.
  `std.exit` inside a generator exits the program, unwinding and
  releasing every live value. Pulling a generator from inside its
  own body (through an alias) is a runtime error, never a reentrant
  resume. Generator nesting counts toward the 256 nested-call
  limit. Generators are single-threaded and cooperative: there is
  no async, no `yield` value sent back in, and no delegation
  syntax; compose with `for` and adapters.
- A generator used as a value has the ordinary function type
  `fn(params) -> Iterator<T>` (defaults not applied, variadic
  parameters taking the collected array, as for every function
  value); calling the value creates a fresh generator. Generator
  bodies never run as JIT native code (see docs/jit.md); scalar
  functions they call still compile on their own.

## Collections

`Map<K, V>` and `Set<T>` are builtin generic hash collections
with literal syntax:

```text
let scores: Map<string, int> = Map<string, int> { "b": 2, "a": 1 }
let seen: Set<int> = Set<int> { 3, 1, 3 }
let empty: Map<string, int> = Map<string, int> {}
```

- Iteration is in insertion order, deterministically: `for`,
  adapters, `keys()`, `values()`, `entries()`, and `elements()`
  all observe the order entries were first inserted. Inserting an
  existing key replaces its value without moving it; removing and
  re-inserting a key appends it at the end. Duplicate keys or
  elements in a literal follow the same rule: the last value wins
  at the first position. Iteration and adapters run over a
  snapshot taken at loop or adapter start, so mutating the
  collection during iteration does not affect the snapshot.
- Collections are shared mutable references: `insert`, `remove`,
  `add`, and `clear` mutate in place, aliases observe the change,
  and no `var` receiver is required. This is unlike array push
  write-back. A map value may reference the map itself (through a
  struct field, for example); such cycles are collected by the
  cycle collector when unreachable.
- Hashable key and element types are `int`, `i32`, `u32`, `u64`,
  `bool`, `char`, `string`, `range`, tuples of hashable types,
  enums whose payloads are all hashable (including `Option<T>`
  with hashable `T`), and type parameters bounded by `Hash`:
  `function count_keys<T: Hash>(m: Map<T, int>) -> int`. Any other
  key type, including `float` and `f32` (NaN), arrays, maps, sets,
  structs, and functions, is a type error wherever the collection
  type appears, and an abstract key without a `Hash` bound is
  rejected. Keys are immutable types, so a stored key's hash
  cannot change while it is in the collection; values may be any
  type.
- Map methods: `get(key) -> Option<V>`, `insert(key, value) ->
  Option<V>` (the previous value), `remove(key) -> Option<V>`,
  `contains(key) -> bool` (also spelled `contains_key`),
  `keys() -> K[]`, `values() -> V[]`, `entries() -> (K, V)[]`,
  `is_empty() -> bool`, and `clear()`. Indexing `m[key]` returns
  the value and is a runtime error when the key is absent; `get`
  is the explicit optional form. Set methods: `add(x) -> bool`
  (whether it was newly inserted), `remove(x) -> bool`,
  `contains(x) -> bool`, `elements() -> T[]`, `is_empty()`, and
  `clear()`. `len` counts entries, and `key in map` /
  `element in set` test membership.
- Equality is order-insensitive: two maps are equal when they hold
  the same keys with equal values, and two sets when they hold the
  same elements. Map equality requires a value type with scalar
  equality. Collections have no ordering and cannot be printed.
- The implementation is an open-addressing hash table (linear
  probing, growth at load factor 0.7) over an insertion-ordered
  entry array. `get`, `contains`, and `insert` are average O(1),
  insert amortized; `remove` is O(n) because entries shift to
  preserve order; `keys`, `values`, `entries`, and `elements` are
  O(n) snapshots. Hashing is deterministic with a fixed seed, so
  iteration order never depends on hash values; hash-flooding
  resistance is not claimed.

## Core methods

- `Option<T>`: `is_some()`, `is_none()`, `unwrap_or(default)`,
  `expect(message)` (runtime error carrying the message on `None`),
  `map(fn(T) -> U) -> Option<U>`, and
  `and_then(fn(T) -> Option<U>) -> Option<U>`.
- `Result<T, E>`: `is_ok()`, `is_err()`, `unwrap_or(default)`,
  `expect(message)`, `map(fn(T) -> U) -> Result<U, E>`, and
  `and_then(fn(T) -> Result<U, E>) -> Result<U, E>`.
- Arrays: `push(value)`, `pop() -> Option<T>`,
  `insert(index, value)`, `remove(index) -> Option<T>`,
  `contains(value)` (scalar elements), `sort()` for `int`, `float`,
  or `string` elements, `sort(fn(T, T) -> int)` with a comparator
  returning negative/zero/positive, `reverse()`, and
  `join(separator)` on `string[]`. Sorting is stable: equal
  elements keep their original order. `pop` on an empty array and
  `remove` out of range return `None`; `insert` out of range is a
  runtime error. The mutating methods (`push`, `pop`, `insert`,
  `remove`, `sort`, `reverse`) require a mutable variable receiver
  and write back a newly allocated array, so other aliases of the
  old array do not observe the mutation. `sort` and `reverse` also
  return the receiver array, so `words.sort().join(", ")` chains.
- Strings (codepoint semantics throughout): `split(separator) ->
  string[]`, `trim()`, `starts_with(prefix)`, `ends_with(suffix)`,
  `contains(needle)`, `replace(old, new)`, `upper()` and `lower()`,
  `byte_len() -> int`, `bytes() -> int[]`, `byte_at(index) -> int`,
  and `chars() -> char[]`, `parse_int() -> Result<int, string>`,
  `parse_i32() -> Result<i32, string>`,
  `parse_u32() -> Result<u32, string>`,
  `parse_u64() -> Result<u64, string>`,
  `parse_float() -> Result<float, string>`, and
  `parse_f32() -> Result<f32, string>`. Splitting on an empty
  separator yields one-codepoint strings, and the empty string split on
  an empty separator yields an empty array; otherwise empty parts
  are kept, so `"".split(",")` is one empty string. Replacing an
  empty needle returns the original string. Parsing is strict and
  whole-string: surrounding spaces, trailing characters, overflow,
  and non-finite float spellings such as `nan` are `Err` values
  (`"invalid int"` / `"invalid float"`), never runtime errors.
  `trim` removes Unicode whitespace (ASCII whitespace, U+00A0,
  U+1680, U+2000..U+200A, U+2028, U+2029, U+202F, U+205F, and
  U+3000). `upper` and `lower` apply simple one-to-one case mapping
  for ASCII, Latin-1, Greek, and Cyrillic; this is not full case
  folding, so mappings that change the codepoint count (such as
  sharp s to SS) and locale rules are not applied.

## Core standard library

The `std` namespace needs no import. A local variable named `std`
or a module imported as `std` shadows it. Only functions exist in
the namespace; `std` alone is not a value. Named arguments are not
accepted for std functions.

| Function | Type | Semantics |
|---|---|---|
| `std.read_file(path)` | `Result<string, string>` | Whole file as text. Failure is `Err("path: os error")`, never a runtime error; invalid UTF-8 content is `Err("path: invalid UTF-8")`. Files over 64 MiB are `Err`. |
| `std.write_file(path, content)` | `Result<int, string>` | Creates or truncates; `Ok` is bytes written. Failure is `Err` as above. |
| `std.read_line()` | `Option<string>` | One stdin line without the trailing newline (`\r\n` also stripped). `None` at end of input; a final line without a newline is `Some`. Invalid UTF-8 input is a runtime error. |
| `std.args()` | `string[]` | Arguments after the script path. An argument that is not valid UTF-8 is a runtime error. |
| `std.env(name)` | `Option<string>` | Environment value; `Some("")` when set but empty, `None` when unset. A value that is not valid UTF-8 is a runtime error. |
| `std.time_now()` | `float` | Seconds since the Unix epoch, wall clock. |
| `std.sleep_ms(ms)` | `void` | Sleeps at least `ms` milliseconds. A negative duration is a runtime error. |
| `std.random_seed(seed)` | `void` | Reseeds the generator. Seed 0 selects the default state. |
| `std.random_int(min, max)` | `int` | Uniform in the inclusive range, without modulo bias. `min > max` is a runtime error. |
| `std.exit(code)` | diverging | Ends the program with `code` as the exit status, unwinding and releasing every live value. It has the expected type where one is known, so `let x: int = std.exit(1)` and `return std.exit(1)` type-check, and a path ending in `std.exit(...)` counts as returning. |

| `std.string_from_bytes(bytes)` | `Result<string, string>` | Validates byte values 0..255 as UTF-8. Invalid input is `Err("invalid UTF-8")`. |
| `std.json_parse(text)` | `Result<JsonValue, string>` | Parses JSON (below). Failure is `Err("invalid JSON at byte N: ...")`, never a runtime error. |
| `std.json_stringify(value)` | `string` | Compact JSON for a `JsonValue`. A non-finite number or nesting deeper than 128 is a runtime error. |

`JsonValue` is a builtin enum, constructed and matched like any
enum: `JsonValue::Null`, `JsonValue::Bool(bool)`,
`JsonValue::Number(float)`, `JsonValue::String(string)`,
`JsonValue::Array(JsonValue[])`, and
`JsonValue::Object(Map<string, JsonValue>)`. The name is reserved.
JSON semantics are explicit:

- Numbers are `float`. Integers above 2^53 lose precision
  (`9007199254740993` parses to the float printed as
  `9007199254740992`), a number overflowing `float` such as
  `1e999` is an `Err`, and stringifying a non-finite number is a
  runtime error, never a fabricated `null`. Integral numbers
  stringify as integers; other numbers use the `float` print rule.
- Objects preserve insertion order in the map; a duplicate key
  takes the last value at the first position, as map literals do.
  Stringify emits compact JSON in that order, escaping quotes,
  backslashes, and control characters (`\u00XX` where no short
  escape exists) and emitting other codepoints as raw UTF-8.
- Parsing is strict JSON: no trailing commas, no leading zeros,
  no `+1` or `.5`, no unescaped control characters in strings, no
  lone surrogates in `\u` escapes (valid surrogate pairs decode),
  and no trailing characters after the top-level value. Whitespace
  is space, tab, newline, and carriage return.
- Nesting deeper than 128 arrays or objects is an `Err` when
  parsing and a runtime error when stringifying, so hostile input,
  hand-built deep values, and cyclic objects (a map containing
  itself through `JsonValue::Object`) fail explicitly instead of
  overflowing the stack or looping forever.

Random is xorshift64* with a fixed default seed: an unseeded
program draws the same sequence on every run, and
`std.random_seed` makes a sequence reproducible. It is not
cryptographic. File contents are text: `std.write_file` writes the
string bytes, and `std.read_file` validates them as UTF-8.

## Deliberately absent
- Trait objects and supertraits: dispatch is static, bounds list
  every trait explicitly, and generic code that needs dynamic
  behavior passes closures instead.
- Async, concurrency, threads, and FFI are out of scope for this
  version. Generators are the cooperative, single-threaded
  suspension mechanism; there is no value sent back into a
  generator, no `yield` delegation syntax, and no generator
  methods.
- There is no package manager, LSP, formatter, debugger, or REPL,
  and no macros, inheritance, exceptions, or null: `Option` and
  `Result` with `match` and `?` are the explicit forms.

## Deliberately absent operators

- Identity `is`: values have no observable identity beyond sharing
  of arrays and strings, and equality already covers scalars,
  ranges, and scalar-payload enums. Revisit if identity becomes
  observable.
- Chained comparisons (`1 < x < 10`): write `1 < x and x < 10`;
  chaining would need a second comparison semantics.
- Elvis and null-coalescing (`?:`, `??`): there is no null; `Option`
  with `match` is the explicit form.
- Spaceship comparison (`<=>`): no ordering type exists to return.
- Unsigned or logical right shift (`>>>`): `int` is signed; the
  arithmetic shift is the one shift.
- Compound assignment as an expression: assignment is a statement,
  keeping side effects explicit. Operator overloading exists only
  through the builtin traits; there are no user-defined operators.
- `a--b` lexes `--` as the decrement token, so write `a - -b` with
  spaces for subtracting a negative.

## Runtime semantics

- Integer division truncates toward zero; `//` floors. Division or
  modulo by zero, integer overflow (including int power), a negative
  int exponent, an out-of-range shift count, out-of-bounds indexing
  or slicing, a negative string repeat count, and exceeding 256
  nested calls are runtime errors reported with a source location;
  they never crash the virtual machine.
- `print` writes the value followed by a newline. `bool` prints as
  `true` or `false`. `float` prints with the equivalent of C `%.15g`,
  so `3.0` prints as `3`.
- Heap values (strings, arrays, struct field storage, enum
  payloads, closure environments, iterator adapter and generator
  state, map and set tables, and captured `var` cells)
  are
  reference-counted and released deterministically when their last
  reference goes away: at scope exit, on reassignment, and when a
  containing array or struct is released. Scalars are not heap
  allocated. A long-running program that drops its references runs
  in bounded memory.
- Reference cycles are collected automatically. A cycle is
  constructible, for example a `struct Node` with an `items: Node[]`
  field stored into its own array; when the last external reference
  to such a cycle goes away, the cycle collector reclaims it without
  user action. A cycle that is still reachable is never collected.
  Collection runs under allocation pressure (when 256 possible cycle
  roots are pending, or after 4096 heap allocations with roots
  pending) and once at program exit. Acyclic values are still
  released deterministically at their last reference, without
  waiting for collection. There are no weak references; none are
  needed for correctness.
- Reference counting and cycle collection are single-threaded.
  Execution is single-threaded; no atomic counting is implied.
  Generators suspend and resume cooperatively on the same thread
  and share this model.

## Command line

```text
freya run [--no-jit] <file.frey> [args...]
freya check <file.frey>
freya disasm <file.frey>
freya test [--no-jit] [--list] [--nocapture] [--filter <text>]
           [path ...]
freya --help
freya --version
```

The entry file extension is not enforced; any readable file is
accepted. Import paths must end in `.frey`. `run`, `check`, and
`disasm` all operate on the whole multi-file program; `disasm` lists
functions from every module under module-qualified names, with generic
instantiations named by their concrete type arguments.
Arguments after the script path are available to the program as
`std.args()`. Exit status: 0 on success or the `int` returned by
`main`, the code passed to `std.exit`, 1 on a parse, type, or
runtime error, 2 on a command-line or file error. `freya test`
discovers `*_test.frey` files under directory paths (the current
directory by default) or tests explicit `.frey` files; its exit
status and output are specified in [testing.md](testing.md).
