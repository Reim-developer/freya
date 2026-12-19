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
declaration = [ "pub" ] ( function | struct ) ;
function    = "function" ident [ type-params ]
              "(" [ params ] ")" "->" type ":" block "end" ;
type-params = "<" ident { "," ident } ">" ;
params      = param { "," param } ;
param       = ident ":" type ;
struct      = "struct" ident [ type-params ] ":"
              { ident ":" type newline } "end" ;
type        = base-type { "[" "]" } ;
base-type   = "void" | "int" | "float" | "bool" | "string"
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
- Declarations are private to their module by default. `pub function`
  and `pub struct` export a declaration.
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
  builtin type or a struct type. `main` must not be generic.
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
call     = ( ident | ident "." ident ) [ type-args ]
           "(" [ args ] ")" ;
primary  = int-literal | float-literal | string-literal
         | "true" | "false" | ident
         | ident [ type-args ] "{" field-inits "}"
         | ident "." ident [ type-args ]
         | ident "." ident [ type-args ] "{" field-inits "}"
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
  variables, and return types. There is no type inference, including
  no inference of generic type arguments.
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

The entry file extension is not enforced; any readable file is
accepted. Import paths must end in `.frey`. `run`, `check`, and
`disasm` all operate on the whole multi-file program; `disasm` lists
functions from every module under module-qualified names, with generic
instantiations named by their concrete type arguments.
Exit status: 0 on success or the `int` returned by `main`, 1 on a
parse, type, or runtime error, 2 on a command-line or file error.
