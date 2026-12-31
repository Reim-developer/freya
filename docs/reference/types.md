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
  field), so `IMMUTABLE VALUE VARIABLE x: Maybe OF integer = None` and a `Result` return
  of `Success(value)` or `Failure(error)` need no type arguments. A variant of a
  one-parameter enumeration whose payload is exactly that parameter also infers
  it from the payload, as `Some(value)` does with no context. Otherwise
  the type arguments are explicit, as in `None OF integer()` and
  `Success OF integer AND string(1)`; without a context and without explicit type
  arguments, `None`, `Success`, and `Failure` are type errors, because the
  missing type argument cannot be inferred.
- Array literals: the element type comes from the annotation
  context or from the first element. An empty array literal
  requires an annotation context.
- Iterator adapter methods: their element types come from the
  receiver and the closure types, and they take no explicit type
  arguments.

## Type syntax

`REFERENCE` is not a type and never appears in type position:
it is a binding property written before the binding name, as
in `IMMUTABLE REFERENCE VARIABLE alias: Counter = counter` or
`PUBLIC IMMUTABLE REFERENCE FIELD next: Maybe OF Node`. There is no
`Reference OF T` and no `Maybe OF REFERENCE Node`. See
[Memory and sharing](memory.md#reference-binding).

```text
type       = [ "SHARED" ] "ARRAY" "OF" type | base-type ;
tuple-type = "(" type "," [ type { "," type } [ "," ] ] ")" ;
base-type  = "void" | "integer" | "float" | "i32" | "u32" | "u64"
           | "f32" | "character" | "boolean" | "string" | "range"
           | ident [ type-args ]
           | ident "::" ident [ type-args ]
           | "Function" "(" [ mode type { "," mode type } ] ")"
             "RETURNS" mode type
           | "Callback" "OF" type
           | "Iterator" "OF" type
           | "Future" "OF" type
           | "Task" "OF" type
           | "Channel" "OF" type
           | "JoinHandle" "OF" type
           | "pointer"
           | [ "SHARED" ] "Map" "OF" type "TO" type
           | [ "SHARED" ] "Set" "OF" type
           | "SHARED" "DYNAMIC" ident [ "::" ident ] [ type-args ]
           | "(" type ")"
           | tuple-type ;
type-args  = "OF" type { ( "AND" | "TO" ) type } ;
```

`SHARED DYNAMIC Trait` is a trait object type, optionally module-qualified and with
trait type arguments, as in `SHARED DYNAMIC Show`, `SHARED DYNAMIC show::Show`, and `SHARED DYNAMIC
Iterator OF integer`; see [Traits](traits.md#trait-objects-dynamic-trait).
`Function(IMMUTABLE VALUE A) RETURNS IMMUTABLE VALUE B` is a type only, and `Function` is reserved in type
position: a bare `Function`, a generic `Function OF T`, and a user type
named `Function` are errors. The value form is `ANONYMOUS FUNCTION
CAPTURE IMMUTABLE VALUE name (IMMUTABLE VALUE x: A) RETURNS IMMUTABLE VALUE B THEN ...`. An array of functions needs
parentheses, `ARRAY OF (Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer)`, because
`Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE ARRAY OF integer` is a function returning an array. A
tuple type `(A, B)` has at least one element; a one-element tuple is
`(A,)`. There is no zero-element tuple: `void` is that type. `void` is a
real type, valid only as a function return type.

## Type aliases

A type alias is declared `TYPE Name = Type`, optionally with
`PUBLIC` or `PRIVATE`, and names an existing type. It is expanded during
checking and creates no new type: the alias and its target are
interchangeable in every type position, including through a
chain of aliases, and no conversion exists or is needed between
them. The target may be any type, including an array, tuple,
`Map`, `Set`, structure, class, enumeration, or `Function(IMMUTABLE VALUE A) RETURNS IMMUTABLE VALUE B` type.
An alias takes no type parameters, so `TYPE Name OF T = ARRAY OF T` is a
syntax error; name a concrete instantiation instead. A recursive
alias, direct or through other aliases or a container such as
`TYPE A = ARRAY OF A`, is an error. An alias to a structure or class can
be constructed with `NEW Alias(...)`, which constructs the
aliased type. A `PUBLIC` alias is named from another module as
`alias::Name`, or bound into scope with
`FROM crate::module IMPORT Name`, like any other
declaration.

## Function types

`Function(IMMUTABLE VALUE A, IMMUTABLE VALUE B) RETURNS IMMUTABLE VALUE C` is the type of a function value taking an
`A` and a `B` and returning a `C`. The parameter list may be
empty, `Function() RETURNS IMMUTABLE VALUE C`, and the return type may be `void`,
`Function(IMMUTABLE VALUE A) RETURNS IMMUTABLE VALUE void`. The return type may itself be a function
type, `Function() RETURNS IMMUTABLE VALUE Function(IMMUTABLE VALUE A) RETURNS IMMUTABLE VALUE B`, and a function type may
appear in any type position, including as a generic argument.
An array suffix binds to the return type, so an array of
functions is parenthesized: `ARRAY OF (Function(IMMUTABLE VALUE A) RETURNS IMMUTABLE VALUE B)`. A named
function and an `ANONYMOUS FUNCTION` value both have
function types, and a value of one function type is
assignable only to the same parameter and return types; there
is no subtyping between function types. Function values have no
equality and cannot be `Map` keys or `Set` elements. Capture
rules for the value forms are stated in
[Declarations](declarations.md#implement-blocks-and-methods).

The parameter and return modes are part of the function type:
`Function(IMMUTABLE REFERENCE Counter) RETURNS IMMUTABLE REFERENCE Counter`
is the type of a function value that takes the caller's place
and returns a place. A named function, an overloaded or generic
function selected by its expected type or explicit type
arguments, and an `ANONYMOUS FUNCTION` with those modes all
have that type, and a call through the value passes and
returns places exactly as a direct call does: a `REFERENCE`
argument must be a place, mutation through the parameter is
visible to the caller, and a `REFERENCE` result may be bound
by a reference binding. A value whose modes differ is a
different function type and is not assignable. Core adapter
closures (`map`, `filter`, `sort`, and the like), FFI
callbacks, and a `thread_spawn` result take plain values, so a
reference signature does not fill those positions.

```freya run
PRIVATE STRUCTURE Counter:
    PUBLIC MUTABLE VALUE FIELD value: integer
END STRUCTURE Counter

PRIVATE FUNCTION bump(IMMUTABLE REFERENCE counter: Counter) RETURNS IMMUTABLE REFERENCE Counter:
    BIND counter.value + 1 TO counter.value

    RETURN counter
END FUNCTION bump

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    MUTABLE VALUE VARIABLE counter: Counter = NEW Counter(value: 41)
    IMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE REFERENCE Counter) RETURNS IMMUTABLE REFERENCE Counter = bump
    IMMUTABLE REFERENCE VARIABLE alias: Counter = f(counter)

    print(counter.value)
    print(alias IDENTICAL TO counter)
END FUNCTION main
```

**Results**

```text
42
true
```

## Numeric types

Numeric types are `integer` (signed 64-bit), `i32`, `u32`, `u64`,
`float` (IEEE 754 binary64), and `f32` (binary32). There is no
implicit numeric conversion, between `integer` and `float` or between
sized types: `1 + 2.5`, `1i32 + 1`, and `1f32 + 1.0` are type
errors.

```freya compile-error
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(1 + 2.5)
END FUNCTION main
```

**Error**

```text
no implicit conversion
```

Conversion is the `AS` form: `x AS integer`, `x AS i32`,
`x AS u32`, `x AS u64`, `x AS float`, and `x AS f32` accept
any numeric `x`, and `BIND source AS TargetType TO target`
states a conversion into a differently typed target. A
same-type `AS` is an error. Integer targets are
range-checked at runtime: an out-of-range value, NaN, or an
infinity is a runtime error, never a wrap or a saturation.
Float to integer truncates toward zero. `x AS f32` rounds
to the nearest binary32 value. A conversion between
unrelated types needs `IMPLEMENT typing::Convert OF Target
FOR Source` with a `convert` method; without it, `AS` is a
compile error naming both types. The implement may be
generic: its parameters unify from the source type, and the
substituted target must equal the written target, with the
implement bounds checked at the conversion. One source type
may implement Convert for several targets at once; the written
target selects the implement, and two implements that could
convert the same source to the same target are a
duplicate-implement error. A parameter
bounded by `typing::Convert OF Target` converts to `Target`,
and a `SHARED DYNAMIC typing::Convert OF Target` value converts
through its vtable:

```freya run
FROM std IMPORT typing

PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:
    PUBLIC MUTABLE VALUE FIELD value: T
END STRUCTURE Box

GENERIC IMPLEMENT typing::Convert OF T FOR Box OF T WHERE T: typing::AnyType:
    PUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Box OF T) RETURNS IMMUTABLE VALUE T:
        RETURN SELF.value
    END FUNCTION convert
END IMPLEMENT Box

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE box: Box OF integer = NEW Box OF integer(value: 41)

    print(box AS integer)
END FUNCTION main
```

**Results**

```text
41
```

The trait-object conversion is the `AS` form with a
`SHARED DYNAMIC Trait` target: `value AS SHARED DYNAMIC Trait`
boxes a concrete or bounded value once, upcasts a subtrait
object to a supertrait view of the same shared object, and
`iterable AS SHARED DYNAMIC Iterator OF T` wraps an iterable as
a dynamic iterator. No expected-type context performs this
conversion implicitly, and a user `Convert` implement cannot
replace it. `AS` binds looser than addition and tighter than
comparison, so `a + b AS float` converts the sum and
`x AS float EQUAL y` compares the converted value; conversions
chain, as in
`value AS SHARED DYNAMIC Named AS SHARED DYNAMIC Show`, and a
nested generic target takes parentheses where the grammar needs
them, as in `value AS SHARED DYNAMIC Iterator OF (ARRAY OF integer)`
and `ARRAY OF (SHARED DYNAMIC Show)`.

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
scalar. A `character` is one scalar value. `c AS integer` is the codepoint and
`n AS character` builds a character from an `integer`, a runtime error when `n` is
not a scalar value. `string + character` and `character + string`
concatenate. Byte access is explicit: `s.byte_len()` counts bytes,
`s.bytes()` is the byte values as `ARRAY OF integer`, `s.byte_at(i)` is one
byte bounds-checked, `s.characters()` is the `ARRAY OF character` of codepoints, and
`strings::from_bytes(bytes)` validates and returns
`Result OF string AND string`.

```freya run
FROM std IMPORT strings

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE greeting: string = "hello"

    print(len(greeting))
    print(greeting.byte_len())
    print(greeting.characters() AT 0)
    print(strings::from_bytes(ARRAY 104, 105 END).value_or("?"))
    print(strings::from_bytes(ARRAY 255 END).is_failure())
END FUNCTION main
```

**Results**

```text
5
5
h
hi
true
```

Invalid UTF-8 never enters a string silently. `fs::read`
returns a `Failure` for invalid file content; `io::read_line`,
`env`, and `args` have no `Result` channel, so invalid
UTF-8 there is a runtime error naming the source.

## Composite types

- Arrays `ARRAY OF T` are value containers. `SHARED ARRAY OF T`
  aliases one shell; see [Memory and sharing](memory.md).
- Structures, classes, and enumerations copy by value. A `SHARED DYNAMIC Trait` value
  is a shared heap object: copying it aliases the same concrete
  value; see [Memory and sharing](memory.md). A structure must declare
  at least one field and must not contain itself by value, directly or
  through a tuple element; containing itself through an array is
  allowed. Construction with `NEW` must set every field exactly
  once, with matching types.
- Tuples copy by value. Elements are read by compile-time numeric
  index (`pair.0`); there are no named tuple fields and no dynamic
  tuple indexing.
- `Map OF K TO V` and `Set OF T` are value containers with
  insertion-order iteration. `SHARED Map OF K TO V` and
  `SHARED Set OF T` alias one shell. Hashable key and element types are
  `integer`, `i32`, `u32`, `u64`, `boolean`, `character`, `string`, `range`,
  tuples of hashable types, enumerations whose payloads are all hashable,
  and type parameters bounded by `Hash`. A recursive enumeration is
  hashable when every payload reachable through its variants is: a
  payload that reaches a non-hashable type through a different
  instantiation of the same enumeration makes the key type
  non-hashable, and a type parameter no payload hashes through does
  not constrain the instantiation. Any other key type,
  including `float`, arrays, maps, sets, structures, and functions, is
  a type error wherever the collection type appears.
- Function types `Function(IMMUTABLE VALUE A) RETURNS IMMUTABLE VALUE B` are values. A variadic function value
  takes the collected array, and defaults are not applied through a
  function value.
- `Iterator OF T` is a lazy shared cursor. Aliasing it shares the
  position; a consumed iterator stays consumed.
- `Maybe OF T`, `Result OF T AND E`, `Pair OF A AND B`, and `JsonValue` are
  builtin. `Pair` is a generic structure with fields `first` and
  `second`.
- `Future OF T` is a suspended asynchronous computation producing a `T`;
  `Task OF T` is a future scheduled on the event loop by
  `spawn_task` from `std::asynchronous`. A task is an owned
  value consumed exactly once, by `AWAIT`, `detach_task`,
  transfer, or a `TaskGroup` join; `is_done` and `cancel`
  borrow it. Storing a task in a container or field transfers
  the obligation to that place, which must be consumed from
  there. A `TaskGroup` is owned the same way and is
  consumed by `AWAIT group.join()` or `detach_group`, and
  spawning into a joined, detached, or transferred group is
  a compile error.
  See [Asynchronous and await](../guide/asynchronous.md).
- `Channel OF T` is a handle to a synchronized message queue,
  shared by every copy of the handle, including across threads.
  Construction states the capacity explicitly:
  `NEW Channel OF T(capacity: 0)` is a rendezvous channel,
  `NEW Channel OF T(capacity: capacity)` bounds the queue, and
  `NEW Channel OF T(capacity: unbounded)` never blocks a sender for space.
  `JoinHandle OF T` owns one spawned thread's result. See
  [Threads and channels](../guide/threads-and-channels.md).
- `pointer` is an opaque C pointer for the FFI boundary. It supports
  no arithmetic in Freya; `ffi::pointer_add` inside `UNSAFE` is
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
