# freya grammar and typing rules

## Program structure

A program is a sequence of function and struct declarations. There are
no top-level statements. Execution starts at `main`, which must take no
parameters and return `void` or `int`. An `int` result becomes the
process exit status.

```text
program     = { declaration } ;
declaration = function | struct ;
function    = "function" ident "(" [ params ] ")" "->" type ":" block "end" ;
params      = param { "," param } ;
param       = ident ":" type ;
struct      = "struct" ident ":" { ident ":" type newline } "end" ;
type        = ("void" | "int" | "float" | "bool" | "string" | ident)
              { "[" "]" } ;
```

Functions and structs are visible regardless of definition order. A
struct must declare at least one field and must not contain itself by
value; containing itself through an array is allowed.

## Statements

```text
block     = { statement } ;
statement = let | var | assign | expr-stmt | if | while | for
          | "break" | "continue" | return ;
let       = "let" ident ":" type "=" expr ;
var       = "var" ident ":" type "=" expr ;
assign    = target "=" expr ;
target    = ident { "." ident | "[" expr "]" } ;
if        = "if" expr ":" block
            { "elif" expr ":" block }
            [ "else" ":" block ] "end" ;
while     = "while" expr ":" block "end" ;
for       = "for" ident ":" "int" "in" expr ".." expr ":" block "end" ;
return    = "return" [ expr ] ;
```

Statements are terminated by a newline. An expression may continue on
the next line after a binary operator, `=`, or inside `()`, `[]`, and
`{}`. Indentation carries no meaning. Comments start with `#` and run
to the end of the line.

The `for` range is half-open: `for i: int in 0..10:` binds `i` to 0
through 9. The loop variable is immutable. Range bounds are evaluated
once, before the first iteration.

## Expressions

```text
expr     = or-expr ;
or-expr  = and-expr { "or" and-expr } ;
and-expr = equality { "and" equality } ;
equality = comparison { ("==" | "!=") comparison } ;
comparison = additive { ("<" | "<=" | ">" | ">=") additive } ;
additive = multiplicative { ("+" | "-") multiplicative } ;
multiplicative = unary { ("*" | "/" | "%") unary } ;
unary    = ("-" | "not") unary | postfix ;
postfix  = primary { "(" [ args ] ")" | "[" expr "]" | "." ident } ;
primary  = int-literal | float-literal | string-literal
         | "true" | "false" | ident
         | ident "{" field-inits "}"
         | "[" [ expr { "," expr } ] "]"
         | "(" expr ")" ;
field-inits = ident ":" expr { "," ident ":" expr } ;
```

Operator precedence, loosest to tightest: `or`, `and`, `==`/`!=`,
`<`/`<=`/`>`/`>=`, `+`/`-`, `*`/`/`/`%`, unary `-`/`not`, postfix
call/index/field. Binary operators are left-associative. `and` and
`or` short-circuit.

String literals are double-quoted and support the escapes `\n`, `\t`,
`\r`, `\\`, `\"`, and `\0`. Strings are byte strings; `len` counts
bytes.

## Typing rules

- The whole program is type-checked before execution. Any type error
  prevents the program from running.
- Annotations are required on variables, parameters, fields, loop
  variables, and return types. There is no type inference.
- There is no implicit numeric conversion. `1 + 2.5` is a type error;
  write `float(1) + 2.5` or `1 + int(2.5)`.
- `void` is a real type, valid only as a function return type. A void
  function uses bare `return` or falls off the end. A non-void function
  must return a value of the declared type on every path.
- `let` bindings, parameters, and loop variables are immutable.
  Assignment requires the target to start from a `var` variable.
- Arithmetic `+ - * /` requires two `int` or two `float` operands.
  `+` also concatenates two strings. `%` requires `int` operands.
- Equality requires two values of the same scalar type (`int`, `float`,
  `bool`, or `string`). Arrays and structs have no equality.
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
  returns `void`; `len` takes a string or array and returns `int`;
  `int` converts `float` to `int` by truncation; `float` converts
  `int` to `float`.

## Runtime semantics

- Integer division truncates toward zero. Division or modulo by zero,
  integer overflow, out-of-bounds indexing, and exceeding 256 nested
  calls are runtime errors reported with a source location; they never
  crash the virtual machine.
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

The file extension is not enforced; any readable file is accepted.
Exit status: 0 on success or the `int` returned by `main`, 1 on a
parse, type, or runtime error, 2 on a command-line or file error.
