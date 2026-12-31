# Declarations

## Program structure

A program is a sequence of modules. The entry module is the file
named on the command line; it imports other modules with `IMPORT`.
A module is a sequence of imports and declarations. There are no
top-level statements. Execution starts at `main` in the entry
module, which must take no parameters, must not be generic, and
must return `void` or `integer`, and must not be asynchronous, foreign, or
native. An `integer` result becomes the process
exit status. A `main` in an imported module is an ordinary
function, never an entry point.

```text
module      = { import | declaration | test-block } ;
import      = [ visibility ] "FROM" module-path "IMPORT"
              import-item { "," import-item } ;
import-item = ident [ "AS" ident ] ;
module-path = ident { "::" ident } ;
visibility  = "PRIVATE" | "PUBLIC" | "EXPORT" ;
declaration = visibility [ "GENERIC" ] ( function
            | generator-function | asynchronous-function
            | unsafe-function | foreign-function
            | native-function
            | structure | class | enumeration | trait | alias
            | constant | annotation )
            | implement ;
test-block  = "TEST" string-literal [ "SKIP" ] ":" block "END"
            | "SETUP" ":" block "END"
            | "TEARDOWN" ":" block "END" ;
generator-function = "GENERATOR" function ;
asynchronous-function = "ASYNCHRONOUS" [ "UNSAFE" ] function
            | "UNSAFE" "ASYNCHRONOUS" function ;
unsafe-function = "UNSAFE" function ;
foreign-function = "UNSAFE" "FOREIGN" "FUNCTION" ident
              "(" [ params ] ")" "RETURNS" return-mode type
              "FROM" "LIBRARY" string-literal
              [ "SYMBOL" string-literal ] ;
native-function = "NATIVE" "FUNCTION" ident
              "(" [ params ] ")" "RETURNS" return-mode type ;
alias       = "TYPE" ident "=" type ;
constant    = "IMMUTABLE" "VALUE" "CONSTANT" ident ":" type
              "=" [ "-" ] literal ;
function    = [ "OVERLOAD" ] "FUNCTION" ident
              "(" [ params ] ")" [ where-clause ]
              "RETURNS" return-mode type ":" block
              "END" "FUNCTION" ident ;
where-clause = "WHERE" bound-entry { "," bound-entry } ;
bound-entry = ident ":" bound ;
bound       = bound-atom { ( "AND" | "OR" ) bound-atom } ;
bound-atom  = type | "(" bound ")" ;
binding-mode = ( "MUTABLE" | "IMMUTABLE" )
              ( "VALUE" | "REFERENCE" ) ;
return-mode = "IMMUTABLE" ( "VALUE" | "REFERENCE" ) ;
params      = param { "," param } ;
param       = binding-mode [ "SHADOW" ] ident ":" type
              [ "..." ] [ "=" literal ] ;
structure   = "STRUCTURE" ident [ where-clause ] ":"
              { visibility binding-mode "FIELD" ident ":"
                type [ "=" expression ] newline }
              "END" "STRUCTURE" ident ;
class       = "CLASS" ident [ where-clause ] ":"
              { class-member } "END" "CLASS" ident ;
class-member = visibility ( binding-mode "FIELD" ident ":"
                type [ "=" expression ] newline
            | "CONSTRUCTOR" "(" [ params ] ")"
              [ ":" block "END" "CONSTRUCTOR" ]
            | "STATIC" function
            | "PROPERTY" ident ":" return-mode type ":" block
              "END" "PROPERTY" ident
            | "PROPERTY" ident "SET" "(" param ")"
              ":" block "END" "PROPERTY" ident
            | function ) ;
enumeration = "ENUMERATION" ident [ where-clause ] ":"
              { ident [ "(" type ")" ] newline }
              "END" "ENUMERATION" ident ;
trait       = "TRAIT" ident [ where-clause ] ":"
              { trait-method } "END" "TRAIT" ident ;
trait-method = "PUBLIC" "FUNCTION" ident "(" params ")"
              "RETURNS" return-mode type
              ( newline | ":" block "END" "FUNCTION" ident ) ;
implement   = "IMPLEMENT" [ "GENERIC" ]
              ( type | trait-bound "FOR" type )
              [ where-clause ] ":"
              { visibility function }
              "END" "IMPLEMENT" ident ;
```

A declaration, a class or structure member, an enumeration variant, and
a parameter may carry annotations, written in an
`ANNOTATIONS` block immediately before it, one entry per
line, each entry after the first led by `AND`. Custom
annotations are declared with an `ANNOTATION` declaration.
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
declaration, import binding, structure and class field, class
method, property, static method and constructor, and implement
method is declared with exactly one visibility tier:
`PRIVATE`, `PUBLIC`, or `EXPORT`. There is no default;
omitting the keyword is an error naming the three choices,
and stacking tiers (`EXPORT PUBLIC`, `PUBLIC EXPORT`) is
an error.
`IMPLEMENT` and test blocks carry no visibility of their
own, and an import binds locally unless a visibility
before `FROM` re-exports a declaration item: an implement
block's methods declare
theirs, and a trait method is always `PUBLIC`, because a trait
is a public contract; a `PRIVATE` trait method or
trait-implementation method is an error.

The tiers nest: `EXPORT` includes `PUBLIC` includes
`PRIVATE` for access. `PRIVATE` names the smallest
enclosing scope: a private top-level declaration or a
private import binding is visible only in its module.
`PUBLIC` is visible across the project, the defining
package: importing modules of the same package reach it,
and a `PUBLIC` import re-exports a declaration there.
`EXPORT` is the stable API outside the package: only
`EXPORT` declarations are reachable from another package,
and an `EXPORT` import re-exports only `EXPORT`
declarations
(see [Modules](modules.md)). The standard library surface
is `EXPORT`. A
private structure field or inherent implement method is accessible
only from the module that declares it, so a structure with a
private field is constructed inside that module, behind a
public function when other modules need values. A private
class member is accessible only from the class body (see
[Classes](classes.md#visibility)). Enumeration variants and
annotation parameters carry no visibility; they follow the
enumeration or annotation declaration.

## Binding modes

Every binding declares its mode in full, in one order:
`MUTABLE` or `IMMUTABLE`, then `VALUE` or `REFERENCE`.
There is no default at any binding position. A missing,
repeated, reversed, or conflicting mode is a plain error.

| Position | Form |
| --- | --- |
| Local | `IMMUTABLE VALUE VARIABLE x: integer = 1` |
| Destructuring element | `VARIABLE (IMMUTABLE VALUE x: integer, MUTABLE VALUE y: integer) = pair` |
| Parameter and receiver | `MUTABLE VALUE SELF: Counter`, `IMMUTABLE REFERENCE value: Counter` |
| Field | `PUBLIC MUTABLE VALUE FIELD count: integer = 0` |
| Return | `RETURNS IMMUTABLE VALUE integer`, `RETURNS IMMUTABLE REFERENCE Counter` |
| Loop | `FOR IMMUTABLE VALUE item: integer IN items:` |
| Pattern | `CASE Some(MUTABLE VALUE inner) THEN inner` |
| Capture | `CAPTURE IMMUTABLE VALUE total, MUTABLE VALUE count` |
| Resource | `USING MUTABLE VALUE conn: Connection = ...:` |
| Select result | `CASE IMMUTABLE VALUE value = channel.recv():` |
| Constant | `PUBLIC IMMUTABLE VALUE CONSTANT LIMIT: integer = 40` |
| Annotation parameter | `IMMUTABLE VALUE path: string` |
| Property getter | `PUBLIC PROPERTY doubled: IMMUTABLE VALUE integer:` |
| Function type | `Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer` |

`SHADOW`, when required, follows the complete mode:
`MUTABLE REFERENCE SHADOW VARIABLE x`. In a destructuring
declaration the outer `VARIABLE` carries no mode; each named
element carries its own, and `_` binds nothing and takes no
mode. A structure pattern field likewise writes its pattern
in full: `Point { x: IMMUTABLE VALUE x }`.

Mutability governs rebinding the binding itself. For a
`REFERENCE` binding it governs retargeting the alias;
mutation through the alias is always allowed. An
`IMMUTABLE VALUE FIELD` cannot be assigned through after
construction. During construction it is initialized once, by
its field initializer or by one direct
`BIND ... TO SELF.field` in the constructor body; see
[Classes](classes.md#constructor). A return mode is always `IMMUTABLE`, because
the receiving binding decides whether the result may be
rebound. A capture mode must match the mode of the outer
binding it names exactly. There is no automatic capture:
the capture list is the complete environment of an
anonymous function.

## Functions

A parameter may declare a literal default: `IMMUTABLE VALUE name: string =
"world"`. Defaults are literals only (`integer`, `float`, `boolean`,
`string`, with a leading `-` on numbers), matching constants.
Parameters with defaults must come after every required parameter.
A parameter may alias the caller's place instead of copying
it: `IMMUTABLE REFERENCE name: T`, or
`MUTABLE REFERENCE name: T` when the parameter may rebind
locally. A function may return a
reference with `RETURNS IMMUTABLE REFERENCE T`, and an inherent or class
method may declare `IMMUTABLE REFERENCE SELF: SELF` to observe the
receiver place itself, including reentrant mutation. Reference
parameters cannot have defaults and cannot be variadic. A
function with a reference parameter or return may be used as
a value of the `Function` type that spells those modes, and
an anonymous function may declare them the same way; see
[Function types](types.md#function-types).
Overload members cannot differ only by reference mode, and a
trait implementation must match the declared reference modes.
The last parameter may be variadic: `IMMUTABLE VALUE values: integer...` collects the
trailing positional arguments into an `ARRAY OF integer` local. It may follow
defaulted parameters, cannot itself have a default, and cannot be
passed by name. `SELF` cannot have a default or be variadic.
Anonymous function parameters cannot have defaults or be
variadic, and an anonymous function declares no type
parameters.

An asynchronous function is declared `ASYNCHRONOUS FUNCTION`, must return
`Future OF T`, and produces a `T` from `RETURN`; calling one
creates a future and runs no body code. An asynchronous anonymous
function is `ASYNCHRONOUS ANONYMOUS FUNCTION CAPTURE MUTABLE REFERENCE name (params) RETURNS IMMUTABLE VALUE Future OF T`
with an expression body after `THEN` or a block body, and methods in
implement, class, and trait declarations may be asynchronous, capturing
`SELF` by value at the call. See
[Asynchronous and await](../guide/asynchronous.md).

An unsafe function is declared `UNSAFE FUNCTION` (or
`ASYNCHRONOUS UNSAFE FUNCTION`). Every call site must be inside an
`UNSAFE` expression, and an unsafe function cannot be used as
a value. Its body is not implicitly unsafe: each unsafe
operation inside it is written with its own `UNSAFE`. The
standard library uses unsafe functions for the raw pointer
operations in [std/ffi](../stdlib/ffi.md).

An unsafe foreign declaration,
`UNSAFE FOREIGN FUNCTION name(params) RETURNS IMMUTABLE VALUE TYPE FROM LIBRARY "library"`,
names a C function with no body. The `UNSAFE` marker and the
library clause are both mandatory; an explicit
`SYMBOL "c_name"` clause after the library clause renames
the symbol, and without one the symbol is the function name.
The declaration is a trust boundary: the signature is trusted,
never verified against the C library. Every call site must be
inside an `UNSAFE` expression, and the signature restrictions
and type mapping are specified in
[FFI and embedding](../guide/ffi-and-embedding.md).

A native declaration, `NATIVE FUNCTION name(params) RETURNS IMMUTABLE VALUE TYPE`, names
a function the embedding program supplies, with no body and no
`UNSAFE` at call sites: values cross as checked embedding
trees. It may be `PUBLIC` and imported. The declared name is the
registration name and is global across modules, so the same
native name declared in two modules is an error. A native function
must not be generic, and its parameters must not be variadic,
defaulted, or `VARIABLE`. Calling one nobody registered is the
runtime error `NATIVE FUNCTION is NOT registered` at the call
site. The registration contract is specified
in [FFI and embedding](../guide/ffi-and-embedding.md).

A generator function is declared `GENERATOR FUNCTION` (with
`PUBLIC` or `PRIVATE`, and generic, with default, named, and variadic parameters
like any function). It must return `Iterator OF T` and the `YIELD`
operand must have type `T`. Calling one runs no body code. A
generator used as a value has the ordinary function type
`ANONYMOUS FUNCTION (params) RETURNS IMMUTABLE VALUE Iterator OF T`.

### Overloading

An overload set is two or more free functions, class methods,
or inherent implement methods that share one name, one visibility,
and one module, each declared with the `OVERLOAD` marker
after the visibility (and after `STATIC` for a static
method) and before the optional `ASYNCHRONOUS` or `GENERATOR`
prefix: `PUBLIC OVERLOAD FUNCTION render(IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE string:`, `PUBLIC OVERLOAD ASYNCHRONOUS FUNCTION fetch(IMMUTABLE VALUE value: integer)
RETURNS Future OF integer:`, `PUBLIC STATIC OVERLOAD FUNCTION make(IMMUTABLE VALUE value:
integer) RETURNS IMMUTABLE VALUE integer:`. A multi-file module is one module for this
rule. No other module can extend the set, and a plain
function or method sharing the set name is an error
(E2101), as is a lone member with no partner.

Members must differ in their parameter types. Parameter
names, defaults, and the return type are not part of the
signature, so two members differing only in those are an
error. For methods the receiver type is part of the set
identity and `SELF` is excluded from the signature; instance
and static methods form separate sets. Default parameters,
variadic parameters, constructors, trait methods,
trait-implementation methods, native functions, and
`UNSAFE FOREIGN` functions cannot carry the marker.

Members may be generic, and a set may mix generic and
non-generic members. Two generic members whose parameter
types agree after renaming their type parameters by position
are duplicates, even when their bounds, return types, or
`ASYNCHRONOUS` and `GENERATOR` forms differ; a bound-only
difference is a duplicate. A call without type arguments
selects only non-generic members, and a call with type
arguments selects only generic members of that arity, so
`render(1)` and `render OF integer(1)` can select different
members. Parameter matching uses the substituted parameter
types, including exact matching of a substituted
`SHARED DYNAMIC Trait` parameter and deferred arguments such as
`None` and an empty
array. When the only applicable member fails its bounds, the
error names the bound. A method set on a generic receiver
pattern such as `Box OF T` matches a concrete receiver such
as `Box OF integer`; method type arguments are combined
implement-first, as in `box.show OF integer AND string("x")`
for a `Box OF integer` receiver and a method parameter `U`.
A static set on a generic class takes the class type
arguments, as in `Box::make OF integer(7)`.

A call selects the member whose parameter types match the
argument types exactly. Resolution performs no implicit
conversion: a concrete argument does not make a
`SHARED DYNAMIC Trait` parameter viable, and the trait object is
written explicitly with `AS` at the call site. A call where no
member is strictly more specific than another applicable member
is ambiguous (E2102) and lists the candidates. A
call matching no member is E2103 and lists the set. Named
arguments select by the member's parameter names. As a
value, type arguments select the generic members of that
arity and no type arguments the non-generic members; among
those, an expected `Function` type selects by the substituted
member type, as in
`IMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE string) RETURNS IMMUTABLE VALUE string = render OF string`.
With no expected type and more than one eligible member, or
with an expected type no eligible member has, it is an error
listing the candidates with their type parameters and bounds.

```freya run
FROM std IMPORT typing

PRIVATE OVERLOAD FUNCTION render(IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE string:
    RETURN "plain integer"
END FUNCTION render

PRIVATE GENERIC OVERLOAD FUNCTION render(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE string:
    RETURN "generic"
END FUNCTION render

PRIVATE GENERIC OVERLOAD FUNCTION render(IMMUTABLE VALUE value: ARRAY OF T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE string:
    RETURN "generic array"
END FUNCTION render

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(render(1))
    print(render OF integer(1))
    print(render OF integer(ARRAY 1, 2 END))
END FUNCTION main
```

**Results**

```text
plain integer
generic
generic array
```

```freya compile-error
PRIVATE OVERLOAD FUNCTION render(IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE string:
    RETURN "integer"
END FUNCTION render

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(render(1))
END FUNCTION main
```

**Error**

```text
has no partner
```

## Structures, enumerations, aliases, and constants

A structure must declare at least one field and must not contain
itself by value, directly or through a tuple element; containing
itself through an array is allowed. A field may declare an
initializer after its type, as in
`PUBLIC MUTABLE VALUE FIELD count: integer = 0`; the initializer
is evaluated fresh for every construction that omits the field,
which named construction may do and positional construction may
not. See [Classes](classes.md#constructor) for the full
initialization rules, which structure and class fields share.

An enumeration variant carries zero or one payload value. Construction is
qualified: `Shape::Circle(1.5)`, `Shape::Point`,
`Outcome::Success OF integer(7)`, and across modules
`shapes::Shape::Circle(1.5)` for a `PUBLIC ENUMERATION`. Generic type
arguments are explicit, apart from the inference exceptions in
[Types](types.md#inference-exceptions).

`Maybe OF T` is builtin with variants `Some(T)` and `None`, and
`Result OF T AND E` is builtin with variants `Success(T)` and `Failure(E)`.
Construction is `Some(value)`, `None`, `Success(value)`, and
`Failure(error)`, or with explicit type arguments: `Some OF integer(1)`,
`None OF integer()`, `Success OF integer AND string(1)`. The void success
of a `Result OF void AND E` is `Success()`, and `Error` is a free type
name: a user-defined structure or class named `Error` works as the
error type in `Result OF void AND Error`. When the type arguments may
instead come from context or from the payload is one of the
inference exceptions stated in
[Types](types.md#inference-exceptions).

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(Some OF integer(41).value_or(0) + 1)
    print(None OF integer().value_or(7))
    print(Success OF integer AND string(3).value_or(0))
END FUNCTION main
```

**Results**

```text
42
7
3
```

A type alias, `TYPE Name = Type`, declared `PUBLIC` or `PRIVATE`, is a
non-generic transparent name for another type, expanded during
checking; recursive aliases are an error. An alias to a structure
or class can be constructed with `NEW Alias(...)`, which
constructs the aliased type. See
[Types](types.md#type-aliases) for the full statement, and
[Types](types.md#function-types) for the `Function(IMMUTABLE VALUE A) RETURNS IMMUTABLE VALUE B`
type an alias commonly names. A constant has an
`integer`, `float`, `boolean`, or `string` type and a literal value (a
leading `-` is allowed on numeric literals); it is read like an
immutable variable and cannot be assigned or captured mutably.

## Implement blocks and methods

An inherent `IMPLEMENT` block declares methods for a structure,
enumeration, or exact bare or `SHARED` `ARRAY`, `Map`, or `Set`
receiver pattern, as in `IMPLEMENT ARRAY OF integer:`,
`GENERIC IMPLEMENT SHARED ARRAY OF T WHERE T: typing::AnyType:`,
and `GENERIC IMPLEMENT Map OF K TO V WHERE K: Hash, V: typing::AnyType:`.
A trait implement, `IMPLEMENT Trait FOR Receiver:`, names the
same receiver forms. The bare and `SHARED` forms are distinct
receivers with no fallback between them, every generic
implement parameter must occur in a container receiver pattern
so the receiver binds it, a repeated parameter must bind the
same type at every occurrence, and nested forms match exactly.
Container blocks close with `END IMPLEMENT ARRAY`,
`END IMPLEMENT Map`, or `END IMPLEMENT Set`; an alias receiver
closes with the alias name. Two plain inherent methods of one
name whose container receiver patterns can match one type in
the same form are one method declared twice, including a
generic pattern beside a concrete receiver it covers; concrete
receivers with different element, key, or value types coexist,
and overload sets follow the overloading rules per exact form.
There is no orphan rule. A static method or property is class
syntax, not implement syntax, for a container receiver as for a
structure receiver. A method's first
parameter is named `SELF` and has the receiver type.
`IMMUTABLE VALUE SELF` is an immutable copy; `MUTABLE VALUE SELF` is a mutable copy
that is written back to the receiver place when the method returns,
so a `MUTABLE VALUE SELF` method must be called on a mutable
place: a mutable variable, a reference binding, a reference
field, or a mutable field, tuple element, array element, or
map entry of a mutable or reference root, as in
`holder.counter.advance()` or `(counters AT 0).advance()`.
Traversing a non-final reference field grants capability for
deeper steps, because traversal enters the shared cell. An
immutable root, an immutable value field on the path, a set
or string element, and a temporary are plain errors: there
is no place the write-back could land. The same mutable
place rules govern a property setter, a trait or dynamic
method, and a mutating core container method. An
asynchronous or generator method captures `SELF` by value,
so its mutations do not write back to the place. Method
calls are `counter.next()`; generic methods take explicit type
arguments, implement parameters first: `repeat.peek OF string AND integer(7)`.

Implement blocks are not exported as declarations; methods travel with
the receiver type, so a `PUBLIC STRUCTURE` iterator can be used by
importing modules. Method resolution order is inherent implement method,
then trait method for the exact receiver form, then core method,
then a structure field holding a
function value, which is called with method-call syntax:
`holder.callback(1)`. If two traits provide the same method name
for a receiver, the call is ambiguous and is a type error; an
inherent method of that name resolves the ambiguity by winning.
An inherent container method therefore shadows a trait or core
method of the same name, including a core container method such
as `push` and an adapter name such as `map`; no signature
distinction is required, because the order is explicit. An
inherent `next` wins the direct call, while `FOR` and adapters
still dispatch the `Iterator` implement. A private inherent
container method is accessible only from its declaring module,
as for a structure receiver.

An anonymous function captures only the bindings its capture
list names, each with the exact mode of its outer binding:
`CAPTURE IMMUTABLE VALUE total, MUTABLE VALUE count` before
the parameters. With no list it captures nothing. Using an outer binding without
declaring it, declaring a capture the body never uses,
capturing a global, function, or constant, and capturing one
binding twice are errors (E1402). `SELF` is captured
explicitly with its mode, for example
`CAPTURE IMMUTABLE VALUE SELF`, like any other binding.

A captured `IMMUTABLE VALUE VARIABLE` binding is copied by value at creation (for
heap values, a retained reference to the same array or
string). A captured `MUTABLE VALUE VARIABLE` binding is captured
through a shared cell: assignment inside the closure is
visible in the enclosing scope and in every other closure
capturing the same `MUTABLE VALUE VARIABLE`, and assignment outside is
visible inside. A nested anonymous function declares its
captures at every level it passes through. A recursive
closure is written through a `MUTABLE VALUE VARIABLE`, whose cell exists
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
  a binding. A payload binding named after a variant of an
  enumeration declared in the same module, or after a builtin
  variant, must declare the shadow with `SHADOW`, as in
  `CASE Circle(IMMUTABLE VALUE SHADOW Circle):`. Bindings are
  immutable, each name binds at most once per pattern, and bindings
  may be captured by lambdas in the guard and arm. There are no
  or-patterns, array patterns, or constant patterns.

An arm may carry a guard: `pattern IF condition THEN value` or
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
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE whole: Maybe OF integer = Some(9)

    print(MATCH whole { CASE IMMUTABLE VALUE value @ Some(IMMUTABLE VALUE n) THEN n + value.value_or(0), CASE None THEN 0 })
    print(MATCH -3 { CASE ..0 THEN "negative", CASE 0 THEN "zero", CASE _ THEN "positive" })
    print(MATCH "freya" { CASE "freya" THEN 1, CASE IMMUTABLE VALUE other THEN 2 })
END FUNCTION main
```

**Results**

```text
18
negative
1
```

---

Previous: [Statements](statements.md) | Next: [Annotations](annotations.md)
