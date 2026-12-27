# Declarations

## Program structure

A program is a sequence of modules. The entry module is the file
named on the command line; it imports other modules with `import`.
A module is a sequence of imports and declarations. There are no
top-level statements. Execution starts at `main` in the entry
module, which must take no parameters, must not be generic, and
must return `void` or `integer`, and must not be asynchronous, foreign, or
native. An `integer` result becomes the process
exit status. A `main` in an imported module is an ordinary
function, never an entry point.

```text
module      = { import | declaration | test-block } ;
import      = "import" string-literal "as" ident ;
visibility  = "public" | "private" ;
declaration = visibility ( function | generator-function
            | asynchronous-function | unsafe-function | foreign-function
            | native-function | macro-decl
            | structure | class | enumeration | trait | alias | constant
            | annotation )
            | implement | visibility use ;
use         = "use" ident "::"
              ( ident [ "as" ident ] | "*" ) ;
test-block  = "test" string-literal [ "skip" ] ":" block "end"
            | "setup" ":" block "end"
            | "teardown" ":" block "end" ;
generator-function = "generator" function ;
asynchronous-function = "asynchronous" [ "unsafe" ] function
            | "unsafe" "asynchronous" function ;
unsafe-function = "unsafe" function ;
foreign-function = [ "unsafe" ] "foreign" "function" ident
              "(" [ params ] ")" "returns" type
              "from" "library" string-literal
              [ "symbol" string-literal ] ;
native-function = "native" "function" ident
              "(" [ params ] ")" "returns" type ;
macro-decl = "macro_rules" "!" ident ":"
              { matcher "=>" transcriber } "end" ;
alias       = "type" ident "=" type ;
constant    = "constant" ident ":" type "=" [ "-" ] literal ;
function    = "function" ident [ type-params ]
              "(" [ params ] ")" "returns" type ":" block "end" ;
type-params = "<" type-param { "," type-param } ">" ;
type-param  = ident [ ":" trait-bound { "+" trait-bound } ] ;
trait-bound = ident [ "." ident ] [ type-args ] ;
params      = param { "," param } ;
param       = [ "variable" ] ident ":" type [ "..." ] [ "=" literal ] ;
structure      = "structure" ident [ type-params ] ":"
              { visibility ident ":" type newline } "end" ;
class       = "class" ident [ type-params ] ":"
              { class-member } "end" ;
class-member = visibility ( ident ":" type newline
            | "constructor" "(" [ params ] ")"
              [ ":" block "end" ]
            | "static" function
            | "property" ident ":" type ":" block "end"
            | "property" ident "set" "(" param ")"
              ":" block "end"
            | function ) ;
enumeration        = "enumeration" ident [ type-params ] ":"
              { ident [ "(" type ")" ] newline } "end" ;
trait       = "trait" ident [ type-params ]
              [ ":" trait-bound { "+" trait-bound } ] ":"
              { trait-method } "end" ;
trait-method = "public" "function" ident "(" params ")"
              "returns" type ( newline | ":" block "end" ) ;
implement        = "implement" [ type-params ]
              ( type | trait-bound "for" type ) ":"
              { visibility function } "end" ;
```

A declaration, a class or structure member, an enumeration variant, and
a parameter may carry annotations, written `@name`,
`@name(arguments)`, or grouped in `@annotations[...]`. Custom
annotations are declared with an `annotation` declaration.
See [Annotations](annotations.md).

Test blocks are native tests, specified in
[Native testing](../advanced/testing.md): `freya run`, `check`, and
`disasm` ignore them entirely, and `freya test` checks and runs the
entry file's blocks with no `main` required.

Functions, structures, and enumerations are visible regardless of definition
order within their module.

## Visibility

Visibility is explicit everywhere a declaration can be reached
from outside its smallest enclosing scope: every top-level
declaration, `use` binding, structure and class field, class
method, property, static method and constructor, and implement
method is declared `public` or `private`. There is no default;
omitting the keyword is an error naming the two choices.
`import`, `implement`, and test blocks carry no
visibility of their own: an implement block's methods declare
theirs, and a trait method is always `public`, because a trait
is a public contract; a `private` trait method or
trait-implementation method is an error.

`private` names the smallest enclosing scope. A private
top-level declaration, `private use` binding, or `uses` binding
is visible only in its module; `public` exports a declaration
to importing modules, and `public use` re-exports it (see
[Modules](modules.md)). A
private structure field or inherent implement method is accessible
only from the module that declares it, so a structure with a
private field is constructed inside that module, behind a
public function when other modules need values. A private
class member is accessible only from the class body (see
[Classes](classes.md#visibility)). Enum variants and
annotation parameters carry no visibility; they follow the
enumeration or annotation declaration.

## Functions

A parameter may declare a literal default: `name: string =
"world"`. Defaults are literals only (`integer`, `float`, `boolean`,
`string`, with a leading `-` on numbers), matching constants.
Parameters with defaults must come after every required parameter.
A parameter may alias the caller's place instead of copying
it: `reference name: T`, or `mutable reference name: T` when
the parameter may rebind locally. A function may return a
reference with `returns reference T`, and an inherent or class
method may declare `reference self: Self` to observe the
receiver place itself, including reentrant mutation. Reference
parameters cannot have defaults and cannot be variadic.
Overload members cannot differ only by reference mode, and a
trait implementation must match the declared reference modes.
The last parameter may be variadic: `values: integer...` collects the
trailing positional arguments into an `integer[]` local. It may follow
defaulted parameters, cannot itself have a default, and cannot be
passed by name. `self` cannot have a default or be variadic.
Anonymous function parameters cannot have defaults or be
variadic, and an anonymous function declares no type
parameters.

An asynchronous function is declared `asynchronous function`, must return
`Future<T>`, and produces a `T` from `return`; calling one
creates a future and runs no body code. An asynchronous anonymous
function is `asynchronous anonymous function [capture name] (params) returns Future<T>`
with an expression body after `=>` or a block body, and methods in
implement, class, and trait declarations may be asynchronous, capturing
`self` by value at the call. See
[Asynchronous and await](../guide/asynchronous.md).

An unsafe function is declared `unsafe function` (or
`asynchronous unsafe function`). Every call site must be inside an
`unsafe` expression, and an unsafe function cannot be used as
a value. Its body is not implicitly unsafe: each unsafe
operation inside it is written with its own `unsafe`. The
standard library uses unsafe functions for the raw pointer
operations in [std/ffi](../stdlib/ffi.md).

A foreign declaration,
`unsafe foreign function name(params) returns type from library "library"`,
names a C function with no body. The library clause is
mandatory; an explicit `symbol "c_name"` clause after it renames
the symbol, and without one the symbol is the function name.
The declaration is a trust boundary: the signature is trusted,
never verified against the C library. Every call site must be
inside an `unsafe` expression, and the signature restrictions
and type mapping are specified in
[FFI and embedding](../guide/ffi-and-embedding.md).

A native declaration, `native function name(params) returns type`, names
a function the embedding program supplies, with no body and no
`unsafe` at call sites: values cross as checked embedding
trees. It may be `public` and imported. The declared name is the
registration name and is global across modules, so the same
native name declared in two modules is an error. A native function
must not be generic, and its parameters must not be variadic,
defaulted, or `variable`. Calling one nobody registered is the
runtime error `native function is not registered` at the call
site. The registration contract is specified
in [FFI and embedding](../guide/ffi-and-embedding.md). A macro
declaration is `macro_rules! name:` followed by
matcher/transcriber rules and `end`, `template name(params)`
with an optional `returns type`, or `macro name(params: ast) returns ast`;
a `comptime function` is callable only from AST macro bodies.
See [Macros](../guide/macros.md).

A generator function is declared `generator function` (with
`public` or `private`, and generic, with default, named, and variadic parameters
like any function). It must return `Iterator<T>` and the `yield`
operand must have type `T`. Calling one runs no body code. A
generator used as a value has the ordinary function type
`anonymous function (params) returns Iterator<T>`.

### Overloading

An overload set is two or more free functions, class methods,
or inherent implement methods that share one name, one visibility,
and one module, each declared with the `overload` marker
after the visibility (and after `static` for a static
method) and before the optional `asynchronous` or `generator`
prefix: `public overload function render(value: integer) returns
string:`, `public overload asynchronous function fetch(value: integer)
returns Future<integer>:`, `public static overload function make(value:
integer) returns integer:`. A multi-file module is one module for this
rule. No other module can extend the set, and a plain
function or method sharing the set name is an error
(E2101), as is a lone member with no partner.

Members must differ in their parameter types. Parameter
names, defaults, and the return type are not part of the
signature, so two members differing only in those are an
error. For methods the receiver type is part of the set
identity and `self` is excluded from the signature; instance
and static methods form separate sets. Generic members,
default parameters, variadic parameters, constructors, trait
methods, trait-implementation methods, native functions, and
`unsafe foreign` functions cannot carry the marker.

A call selects the member whose parameter types match the
argument types exactly. Resolution performs no implicit
numeric conversion. The one implicit conversion is coercion
of an argument to a `dynamic Trait` parameter; a member matching
exactly beats a member needing a coercion, and a call where
two members apply only through different coercions, or where
no member is strictly more specific than another applicable
member, is ambiguous (E2102) and lists the candidates. A
call matching no member is E2103 and lists the set. Named
arguments select by the member's parameter names. As a
value, a set name is selected by an expected `Function` type;
with no expected type, or with one no member has, it is an
error listing the candidates.

```freya compile-error
private overload function render(value: integer) returns string:
    return "integer"
end

private function main() returns void:
    print(render(1))
end
// error: has no partner
```

## Structures, enumerations, aliases, and constants

A structure must declare at least one field and must not contain
itself by value, directly or through a tuple element; containing
itself through an array is allowed.

An enumeration variant carries zero or one payload value. Construction is
qualified: `Shape::Circle(1.5)`, `Shape::Point`,
`Outcome<integer>::Success(7)`, and across modules
`shapes::Shape::Circle(1.5)` for a `public enumeration`. Generic type
arguments are explicit, apart from the inference exceptions in
[Types](types.md#inference-exceptions).

`Option<T>` is builtin with variants `Some(T)` and `None`, and
`Result<T, E>` is builtin with variants `Success(T)` and `Failure(E)`.
Construction is `Some(value)`, `None`, `Success(value)`, and
`Failure(error)`, or with explicit type arguments: `Some<integer>(1)`,
`None<integer>()`, `Success<integer, string>(1)`. The void success
of a `Result<void, E>` is `Success()`, and `Error` is a free type
name: a user-defined structure or class named `Error` works as the
error type in `Result<void, Error>`. When the type arguments may
instead come from context or from the payload is one of the
inference exceptions stated in
[Types](types.md#inference-exceptions).

```freya run
private function main() returns void:
    print(Some<integer>(41).value_or(0) + 1)
    print(None<integer>().value_or(7))
    print(Success<integer, string>(3).value_or(0))
end
// output:
// 42
// 7
// 3
```

A type alias, `type Name = Type`, declared `public` or `private`, is a
non-generic transparent name for another type, expanded during
checking; recursive aliases are an error. An alias to a structure
or class can be constructed with `new Alias(...)`, which
constructs the aliased type. See
[Types](types.md#type-aliases) for the full statement, and
[Types](types.md#function-types) for the `Function(A) returns B`
type an alias commonly names. A constant has an
`integer`, `float`, `boolean`, or `string` type and a literal value (a
leading `-` is allowed on numeric literals); it is read like an
immutable variable and cannot be assigned or captured mutably.

## Implement blocks and methods

An `implement` block declares methods for a structure or enumeration receiver type. A
method's first parameter is named `self` and has the receiver type.
`self` is an immutable copy; `mutable variable self` is a mutable copy
that is written back to the receiver variable when the method returns,
so a `mutable variable self` method must be called on a mutable
variable, not a temporary or an immutable `variable` binding. Method
calls are `counter.next()`; generic methods take explicit type
arguments, implement parameters first: `repeat.peek<string, integer>(7)`.

Implement blocks are not exported as declarations; methods travel with
the receiver type, so a `public structure` iterator can be used by
importing modules. Method resolution order is inherent implement method,
then trait method, then core method, then a structure field holding a
function value, which is called with method-call syntax:
`holder.callback(1)`. If two traits provide the same method name
for a receiver, the call is ambiguous and is a type error; an
inherent method of that name resolves the ambiguity by winning.

An anonymous function captures only the bindings its capture
list names: `[capture total, count]` before the parameters, or
`[auto capture]` for every free variable the body uses. With
no list it captures nothing. Using an outer binding without
declaring it, declaring a capture the body never uses,
capturing a global, function, or constant, and capturing one
binding twice are errors (E1402). `self` is captured
explicitly with `[capture self]`, like any other binding.

A captured `variable` binding is copied by value at creation (for
heap values, a retained reference to the same array or
string). A captured `mutable variable` binding is captured
through a shared cell: assignment inside the closure is
visible in the enclosing scope and in every other closure
capturing the same `mutable variable`, and assignment outside is
visible inside. A nested anonymous function declares its
captures at every level it passes through. A recursive
closure is written through a `mutable variable`, whose cell exists
before the closure is created, and names itself in its
capture list.

## Patterns

Patterns appear in match expressions and match statements, over a
scrutinee of any type. Patterns nest:

- Variant patterns `Some(pattern)`, `None`, optionally qualified
  `Shape::Circle(pattern)` or `shapes::Shape::Circle(pattern)`. A
  payload variant written without parentheses discards the payload,
  and `Some(_)` discards it explicitly.
- Tuple patterns `(pattern, pattern)`, including the one-element
  form `(pattern,)`; a parenthesized pattern groups.
- Struct patterns `Point { x: pattern, y }`, where the shorthand
  `y` binds the field, and `Point { x: pattern, .. }` ignores the
  remaining fields. Without `..` every field must be listed, and
  unknown or repeated fields are type errors. Struct patterns take
  no type arguments; the scrutinee type determines the
  instantiation, and module structures qualify as
  `shapes::Point { .. }`.
- Literal patterns for `integer`, `float`, `boolean`, and `string`,
  including negative numbers and suffixed literals for every sized
  type, matched by equality. `-0.0` matches `0.0`, and no literal
  matches NaN.
- Integer range patterns `1..5`, `1..=5`, `..5`, `..=5`, and `5..`,
  with optionally negative bounds. Range patterns accept `integer`,
  `i32`, and `u32` values with bounds of the same type; `u64` and
  `f32` have literal patterns only. An empty range is a type error.
- Binding patterns: a bare name binds the matched value, and
  `name @ pattern` binds the whole value as well as the subpattern
  bindings. `_` matches anything and binds nothing. A bare name
  that is a variant of the scrutinee enumeration is a variant pattern, not
  a binding; rename the binding to shadow it. Bindings are
  immutable, each name binds at most once per pattern, and bindings
  may be captured by lambdas in the guard and arm. There are no
  or-patterns, array patterns, or constant patterns.

An arm may carry a guard: `pattern if condition => value` or
`pattern if condition:` in statement form. The guard is checked
with the pattern bindings in scope and must be `boolean`; it runs only
after the pattern matches, and a false guard falls through to the
next arm. A guarded arm contributes no coverage to exhaustiveness.

Matching is exhaustive, checked by pattern-matrix usefulness over
nested patterns, literals, and ranges: a match that does not cover
every value is a type error naming a witness pattern, as in "match
is not exhaustive: pattern `Some(None)` is not covered". An arm
that can never match because earlier unguarded arms already cover
it is an unreachable-arm type error, whether or not it has a guard.

```freya run
private function main() returns void:
    variable whole: Option<integer> = Some(9)
    print(match whole { case value @ Some(n) => n + value.value_or(0), case None => 0 })
    print(match -3 { case ..0 => "negative", case 0 => "zero", case _ => "positive" })
    print(match "freya" { case "freya" => 1, case other => 2 })
end
// output:
// 18
// negative
// 1
```

---

Previous: [Statements](statements.md) | Next: [Annotations](annotations.md)
