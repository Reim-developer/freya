# Types

Annotations are required on variables, parameters, fields, loop
variables, and return types. There is no general type inference,
including no inference of generic type arguments, apart from the
exceptions below. The whole program is type-checked before
execution; any type error prevents the program from running.

## Inference exceptions

These are the only places a type is taken from context instead of
being written out:

- - Enum variant construction: the type arguments come from an annotated
  context of the same enumeration type (annotation, parameter, return, or
  field), so `variable x: Option<integer> = None` and a `Result` return
  of `Success(value)` or `Failure(error)` need no type arguments. A variant of a
  one-parameter enumeration whose payload is exactly that parameter also infers
  it from the payload, as `Some(value)` does with no context. Otherwise
  the type arguments are explicit, as in `None<integer>()` and
  `Success<integer, string>(1)`; without a context and without explicit type
  arguments, `None`, `Success`, and `Failure` are type errors, because the
  missing type argument cannot be inferred.
- Array literals: the element type comes from the annotation
  context or from the first element. An empty array literal
  requires an annotation context.
- Iterator adapter methods: their element types come from the
  receiver and the closure types, and they take no explicit type
  arguments.

## Type syntax

`reference` is not a type and never appears in type position:
it is a binding property written before the binding name, as
in `reference variable alias: Counter = counter` or
`public reference field next: Option<Node>`. There is no
`Reference<T>` and no `Option<reference Node>`. See
[Memory and sharing](memory.md#reference-binding).

```text
type       = base-type { "[" "]" } ;
tuple-type = "(" type "," [ type { "," type } [ "," ] ] ")" ;
base-type  = "void" | "integer" | "float" | "i32" | "u32" | "u64"
           | "f32" | "character" | "boolean" | "string" | "range"
           | ident [ type-args ]
           | ident "." ident [ type-args ]
           | "Function" "(" [ type { "," type } ] ")" "returns" type
           | "Callback" "<" type ">"
           | "Iterator" "<" type ">"
           | "Future" "<" type ">"
           | "Task" "<" type ">"
           | "Channel" "<" type ">"
           | "JoinHandle" "<" type ">"
           | "pointer"
           | "Map" "<" type "," type ">"
           | "Set" "<" type ">"
           | "dynamic" ident [ "." ident ] [ type-args ]
           | "(" type ")"
           | tuple-type ;
type-args  = "<" type { "," type } ">" ;
```

`dynamic Trait` is a trait object type, optionally module-qualified and with
trait type arguments, as in `dynamic Show`, `dynamic show.Show`, and `dynamic
Iterator<integer>`; see [Traits](traits.md#trait-objects-dynamic-trait).
`Function(A) returns B` is a type only, and `Function` is reserved in type
position: a bare `Function`, a generic `Function<T>`, and a user type
named `Function` are errors. The value form is `anonymous function
[capture name] (x: A) returns B => ...`. An array of functions needs
parentheses, `(Function(integer) returns integer)[]`, because
`Function(integer) returns integer[]` is a function returning an array. A
tuple type `(A, B)` has at least one element; a one-element tuple is
`(A,)`. There is no zero-element tuple: `void` is that type. `void` is a
real type, valid only as a function return type.

## Type aliases

A type alias is declared `type Name = Type`, optionally with
`public` or `private`, and names an existing type. It is expanded during
checking and creates no new type: the alias and its target are
interchangeable in every type position, including through a
chain of aliases, and no conversion exists or is needed between
them. The target may be any type, including an array, tuple,
`Map`, `Set`, structure, class, enumeration, or `Function(A) returns B` type.
An alias takes no type parameters, so `type Name<T> = T[]` is a
syntax error; name a concrete instantiation instead. A recursive
alias, direct or through other aliases or a container such as
`type A = A[]`, is an error. An alias to a structure or class can
be constructed with `new Alias(...)`, which constructs the
aliased type. A `public` alias is named from another module as
`alias::Name` or `crate::module::Name`, or bound into scope with
`uses Name from crate::module` or `private use alias::Name`, like
any other declaration.

## Function types

`Function(A, B) returns C` is the type of a function value taking an
`A` and a `B` and returning a `C`. The parameter list may be
empty, `Function() returns C`, and the return type may be `void`,
`Function(A) returns void`. The return type may itself be a function
type, `Function() returns Function(A) returns B`, and a function type may
appear in any type position, including as a generic argument.
An array suffix binds to the return type, so an array of
functions is parenthesized: `(Function(A) returns B)[]`. A named
function and an `anonymous function` value both have
function types, and a value of one function type is
assignable only to the same parameter and return types; there
is no subtyping between function types. Function values have no
equality and cannot be `Map` keys or `Set` elements. Capture
rules for the value forms are stated in
[Declarations](declarations.md#implement-blocks-and-methods).

## Numeric types

Numeric types are `integer` (signed 64-bit), `i32`, `u32`, `u64`,
`float` (IEEE 754 binary64), and `f32` (binary32). There is no
implicit numeric conversion, between `integer` and `float` or between
sized types: `1 + 2.5`, `1i32 + 1`, and `1f32 + 1.0` are type
errors.

```freya compile-error
private function main() returns void:
    print(1 + 2.5)
end
// error: no implicit conversion
```

Conversions are explicit builtin calls: `integer(x)`, `i32(x)`,
`u32(x)`, `u64(x)`, `float(x)`, and `f32(x)` accept any numeric
`x`. Integer targets are range-checked at runtime: an out-of-range
value, NaN, or an infinity is a runtime error, never a wrap or a
saturation. Float to integer truncates toward zero. `f32(x)` rounds
to the nearest binary32 value.

Integer arithmetic is checked for every integer type, including
`integer`: overflow in `+`, `-`, `*`, `**`, negation, `abs`, and the
minimum divided by `-1` is a runtime error, as are division or
modulo by zero. The explicit wrapping forms are the core methods
`wrapping_add(other)`, `wrapping_sub(other)`, and
`wrapping_mul(other)`, which reduce modulo 2^width. `f32`
arithmetic is performed in binary32 and `float` arithmetic in
binary64; float division by zero remains a runtime error. Unary
`-` requires a signed integer or a float; negating an unsigned
value is a type error.

Sized integers print in decimal across their full range; `f32`
prints with 9 significant digits and `float` with 15, in both
`print` and interpolation. `3.0` prints as `3`.

## Text types

Strings are always valid UTF-8, and `len` counts codepoints, not
bytes and not grapheme clusters: a combining sequence counts each
scalar. A `character` is one scalar value. `integer(c)` is the codepoint and
`character(n)` builds a character from an `integer`, a runtime error when `n` is
not a scalar value. `string + character` and `character + string`
concatenate. Byte access is explicit: `s.byte_len()` counts bytes,
`s.bytes()` is the byte values as `integer[]`, `s.byte_at(i)` is one
byte bounds-checked, `s.characters()` is the `character[]` of codepoints, and
`strings::from_bytes(bytes)` validates and returns
`Result<string, string>`.

```freya run
import std::strings from std as strings

private function main() returns void:
    variable greeting: string = "hello"
    print(len(greeting))
    print(greeting.byte_len())
    print(greeting.characters()[0])
    print(strings::from_bytes([104, 105]).value_or("?"))
    print(strings::from_bytes([255]).is_failure())
end
// output:
// 5
// 5
// h
// hi
// true
```

Invalid UTF-8 never enters a string silently. `fs::read`
returns a `Failure` for invalid file content; `io::read_line`,
`env`, and `args` have no `Result` channel, so invalid
UTF-8 there is a runtime error naming the source.

## Composite types

- Arrays `T[]` are shared references.
- Structures, classes, and enumerations copy by value. A `dynamic Trait` value
  is a shared heap object: copying it aliases the same concrete
  value; see [Memory and sharing](memory.md). A structure must declare
  at least one field and must not contain itself by value, directly or
  through a tuple element; containing itself through an array is
  allowed. Construction with `new` must set every field exactly
  once, with matching types.
- Tuples copy by value. Elements are read by compile-time numeric
  index (`pair.0`); there are no named tuple fields and no dynamic
  tuple indexing.
- `Map<K, V>` and `Set<T>` are shared mutable references with
  insertion-order iteration. Hashable key and element types are
  `integer`, `i32`, `u32`, `u64`, `boolean`, `character`, `string`, `range`,
  tuples of hashable types, enumerations whose payloads are all hashable,
  and type parameters bounded by `Hash`. Any other key type,
  including `float`, arrays, maps, sets, structures, and functions, is
  a type error wherever the collection type appears.
- Function types `Function(A) returns B` are values. A variadic function value
  takes the collected array, and defaults are not applied through a
  function value.
- `Iterator<T>` is a lazy shared cursor. Aliasing it shares the
  position; a consumed iterator stays consumed.
- `Option<T>`, `Result<T, E>`, `Pair<A, B>`, and `JsonValue` are
  builtin. `Pair` is a generic structure with fields `first` and
  `second`.
- `Future<T>` is a suspended asynchronous computation producing a `T`;
  `Task<T>` is a future scheduled on the event loop by
  `spawn`. Both are shared references to one computation.
  See [Asynchronous and await](../guide/asynchronous.md).
- `Channel<T>` is a handle to a synchronized message queue,
  shared by every copy of the handle, including across threads.
  Construction states the capacity explicitly:
  `new Channel<T>(capacity: 0)` is a rendezvous channel,
  `new Channel<T>(capacity: capacity)` bounds the queue, and
  `new Channel<T>(capacity: unbounded)` never blocks a sender for space.
  `JoinHandle<T>` owns one spawned thread's result. See
  [Threads and channels](../guide/threads-and-channels.md).
- `pointer` is an opaque C pointer for the FFI boundary. It supports
  no arithmetic in Freya; `ffi::pointer_add` inside `unsafe` is
  the explicit form. See
  [FFI and embedding](../guide/ffi-and-embedding.md).

## Equality and comparison

Equality requires two values of the same type where the type is a
scalar (`integer`, `i32`, `u32`, `u64`, `float`, `f32`, `boolean`,
`string`), a `range`, a tuple whose elements all support equality,
or an enumeration whose variant payloads are all scalar. Arrays and
structures have no equality. Maps and sets compare order-insensitively
when their values support scalar equality. `assert_eq` is the
explicit structural comparison and is wider; see
[Builtins](builtins.md#assertions).

Comparison requires two operands of the same numeric type, or two
strings, or two characters by codepoint. String comparison is byte-wise
lexicographic, which orders by codepoint for UTF-8. Struct and enumeration
receivers compare through an `Ord` implement; see [Traits](traits.md).

---

Previous: [Lexical structure](lexical.md) | Next: [Expressions](expressions.md)
