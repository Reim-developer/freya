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
module      = { import | declaration } ;
import      = "import" string-literal "as" ident ;
declaration = [ "pub" ] ( function | struct | enum )
            | impl ;
function    = "function" ident [ type-params ]
              "(" [ params ] ")" "->" type ":" block "end" ;
type-params = "<" ident { "," ident } ">" ;
params      = param { "," param } ;
param       = [ "var" ] ident ":" type ;
struct      = "struct" ident [ type-params ] ":"
              { ident ":" type newline } "end" ;
enum        = "enum" ident [ type-params ] ":"
              { ident [ "(" type ")" ] newline } "end" ;
impl        = "impl" [ type-params ] type ":"
              { function } "end" ;
type        = base-type { "[" "]" } ;
base-type   = "void" | "int" | "float" | "bool" | "string" | "range"
            | ident [ type-args ]
            | ident "." ident [ type-args ] ;
type-args   = "<" type { "," type } ">" ;
```

Functions and structs are visible regardless of definition order
within their module. A struct must declare at least one field and must
not contain itself by value; containing itself through an array is
allowed.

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
  `pub struct`, and `pub enum` export a declaration. Impl blocks are
  not exported as declarations; methods travel with the receiver type,
  so a `pub struct` iterator can be used by importing modules.
- Imported declarations are reached only through the module alias:
  `math.add(1, 2)`, `math.Box<int>`, `math.Box<int> { value: 1 }`.
  Unqualified imported names do not leak into the importing module.
  There is no re-export: a module cannot forward another module's
  declarations.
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
  `struct Pair<A, B>:`. Type arguments may nest:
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
  bare `T` are type errors. There are no constraints or traits in
  this version, so generic code cannot assume any operation on `T`.
  Operations become available on concrete instantiations through
  ordinary typed code, for example by passing `Box<int>` to a
  function that reads its `int` field.
- A type parameter must not be declared twice, and must not shadow a
  builtin type, a struct type, or an enum type. `main` must not be
  generic. Generic enums and generic impl blocks follow the same
  rules: `enum Result<T>:`, `impl<T> Repeat<T>:`.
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
          | "break" | "continue" | return ;
let       = "let" ident ":" type "=" expr ;
var       = "var" ident ":" type "=" expr ;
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
the next line after a binary operator, `=`, or inside `()`, `[]`, and
`{}`. Indentation carries no meaning. Comments start with `#` and run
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
              | "." ident [ type-args ] "(" [ args ] ")" } ;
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
            | "(" expr ")" ;
field-inits = ident ":" expr { "," ident ":" expr } ;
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
| 15 | call, index, slice, field, method call | left |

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
  and support equality), substring in string (byte-wise; the empty
  substring is always found), and `int` in range. `not in` negates.
  The result is `bool`.
- Slicing `a[start..end]`, `a[start..]`, `a[..end]`, and `a[..]`
  copies a subarray or substring. Bounds are explicit errors, never
  clamped: `0 <= start <= end <= len` must hold or the slice is a
  runtime error. String indexing `s[i]` returns the one-byte string
  at byte `i`, bounds-checked.
- `start..end` is a `range` value (end exclusive) and `start..=end`
  includes the end. Bounds are `int`. `len(range)` is the element
  count, zero for an empty range, saturating at the maximum `int`.
  Ranges support equality and membership and are iterable.

String literals are double-quoted and support the escapes `\n`, `\t`,
`\r`, `\\`, `\"`, and `\0`. Strings are byte strings; `len` counts
bytes.

## Typing rules

- The whole program is type-checked before execution. Any type error
  prevents the program from running.
- Annotations are required on variables, parameters, fields, loop
  variables, and return types. There is no type inference, including
  no inference of generic type arguments.
- There is no implicit numeric conversion. `1 + 2.5` is a type error;
  write `float(1) + 2.5` or `1 + int(2.5)`.
- `void` is a real type, valid only as a function return type. A void
  function uses bare `return` or falls off the end. A non-void function
  must return a value of the declared type on every path.
- `let` bindings, loop variables, and parameters are immutable
  unless declared `var`. A `var` parameter is a mutable local copy.
  Assignment requires the target to start from a `var` variable.
  Strings are immutable: there is no assignment through a string
  index.
- Arithmetic `+ - * / ** //` requires two `int` or two `float`
  operands. `+` also concatenates two strings and `*` repeats a
  string by an `int`. `%` and the bitwise and shift operators
  require `int` operands.
- Equality requires two values of the same type where the type is a
  scalar (`int`, `float`, `bool`, `string`), a `range`, or an enum
  whose variant payloads are all scalar. Arrays, structs, and enums
  with heap payloads have no equality.
- Comparison requires two `int`, two `float`, or two `string`
  operands. String comparison is byte-wise lexicographic.
- `and`, `or`, and `not` require `bool` operands. Conditions must be
  `bool`.
- Array literals take their element type from the annotation context,
  or from the first element. An empty array literal requires an
  annotation context.
- Struct literals must set every field exactly once, with matching
  types. Structs copy by value on assignment, argument passing, and
  return. Arrays are shared references.
- Builtins: `print` takes one `int`, `float`, `bool`, or `string` and
  returns `void`; `len` takes a string, array, or range and returns
  `int`; `int` converts `float` to `int` by truncation; `float`
  converts `int` to `float`.

## Enums, Option, and match

```text
enum Shape:
	Circle(float)
	Point
end

enum Result<T>:
	Ok(T)
	Err(string)
end
```

- A variant carries zero or one payload value. Construction is
  qualified: `Shape::Circle(1.5)`, `Shape::Point`,
  `Result<int>::Ok(7)`, and across modules `shapes.Shape::Circle(1.5)`
  for a `pub enum`. Generic type arguments are explicit, as with
  structs, except for the builtin `Option<T>` below.
- `Option<T>` is builtin with variants `Some(T)` and `None`. The
  names `Option`, `Some`, and `None` are reserved. Construction is
  `Some(value)` and `None`; the type argument is inferred from an
  annotated `Option<T>` context (annotation, parameter, return, or
  field), or written explicitly: `Some<int>(1)`, `None<int>()`.
  Without a context and without explicit type arguments, `None` is a
  type error.
- `match` is an expression with `=>` arms and a statement with
  colon/`end` arms. Patterns name a variant, optionally qualified,
  and bind the payload to a new immutable variable, or discard it
  with `Some(_)`. `_` matches anything. Matching is exhaustive: a
  missing variant without a wildcard is a type error naming the
  variant, and matching a variant twice is a type error. Match
  expression arms must all have the same type. A match statement
  returns on every path only when every arm returns.
- Enum values copy by value like structs; the payload is retained
  and released with the enum value. Cycles through an enum payload
  inside an array are collected like any other cycle.

## Methods and the iterator protocol

```text
struct Counter:
	current: int
	limit: int
end

impl Counter:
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
  There is no operator overloading for user types.
- `for x: T in iterable:` accepts an array (element type is the
  array element type), a string (one-byte `string` per iteration;
  strings are byte strings), a range (`int`), or a user iterator:
  a struct or enum with an impl method `next` taking only `self`
  and returning `Option<T>`. The declared loop variable type must
  equal `T`. A generic iterator takes its type arguments from the
  receiver instantiation; `next` must not declare its own type
  parameters.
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
- Iterator adapters such as `map` and `filter` require closures or
  function values, which freya does not have yet; they are future
  work and are not faked with special syntax.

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
- Operator overloading, and compound assignment as an expression:
  assignment is a statement, keeping side effects explicit.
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
- Heap values (strings, arrays, and struct field storage) are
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
  Cooperative asynchronous execution, if added, shares this model.

## Command line

```text
freya run <file.frey>
freya check <file.frey>
freya disasm <file.frey>
freya --help
freya --version
```

The entry file extension is not enforced; any readable file is
accepted. Import paths must end in `.frey`. `run`, `check`, and
`disasm` all operate on the whole multi-file program; `disasm` lists
functions from every module under module-qualified names, with generic
instantiations named by their concrete type arguments.
Exit status: 0 on success or the `int` returned by `main`, 1 on a
parse, type, or runtime error, 2 on a command-line or file error.
