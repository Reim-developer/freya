# Generics

A function, structure, class, enumeration, implement, method, or trait declares
type parameters with the `GENERIC` keyword and a `WHERE` clause.
The modifier order is visibility, `GENERIC`, then `OVERLOAD`,
`ASYNCHRONOUS`, or `GENERATOR`, then `FUNCTION`; an implement writes
`GENERIC IMPLEMENT` with no visibility. Every type parameter is
declared by a `WHERE` entry with an explicit bound, and a generic
declaration without a `WHERE` clause, or a `WHERE` clause without
`GENERIC`, is an error. The explicitly unconstrained bound is
`typing::AnyType` from `std/typing`, imported with
`FROM std IMPORT typing`; every type satisfies it and
it grants no capability. Type arguments at use sites follow `OF`, joined by `AND`, or by
`TO` for `Map`. A nested generic argument is parenthesized, so the
grouping is explicit and a flat chain never appears:
`Maybe OF (Result OF string AND Error)`,
`Map OF string TO (ARRAY OF integer)`,
`ARRAY OF (Maybe OF (Result OF string AND Error))`. A single level
takes no parentheses: `Maybe OF integer`.

```freya run
FROM std IMPORT typing

PRIVATE GENERIC STRUCTURE Duo WHERE A: typing::AnyType, B: typing::AnyType:
    PUBLIC MUTABLE VALUE FIELD first: A
    PUBLIC MUTABLE VALUE FIELD second: B
END STRUCTURE Duo

PRIVATE GENERIC FUNCTION identity(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:
    RETURN value
END FUNCTION identity

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE pair: Duo OF string AND integer = NEW Duo OF string AND integer(first: "freya", second: 7)

    print(pair.first)
    print(identity OF integer(pair.second))
END FUNCTION main
```

**Results**

```text
freya
7
```

## Explicit type arguments

Type arguments are always explicit at call, construction, and
annotation sites. There is no type argument inference: omitting the
type arguments of a generic function or structure is a type error, and
supplying type arguments to a non-generic declaration is a type
error. A generic function used as a value requires explicit type
arguments: `identity OF integer`.

```freya compile-error
FROM std IMPORT typing

PRIVATE GENERIC FUNCTION identity(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:
    RETURN value
END FUNCTION identity

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(identity(42))
END FUNCTION main
```

**Error**

```text
type argument
```

Generic methods take explicit type arguments at the call site, implement
parameters first: `heap.push OF integer(3)`,
`repeat.peek OF string AND integer(7)`. The exceptions to explicit
type arguments are stated once in
[Types](types.md#inference-exceptions).

Generic overload members follow the same rule. A call without
type arguments selects only non-generic members of the set,
and a call with type arguments only generic members of that
arity; matching uses the substituted parameter types. Method
sets match a generic receiver pattern against the concrete
receiver and take combined implement-first type arguments,
and a static set on a generic class takes the class type
arguments. A generic member used as a value is written with
its type arguments and selected by its substituted expected
`Function` type. Members whose parameter types agree after
renaming type parameters by position are duplicates regardless
of bounds, return type, or asynchronous form. See
[Declarations](declarations.md#overloading).

## Checking generic declarations

A generic declaration is type-checked once, with its type parameters
abstract. A value of bare type parameter type `T` may be assigned,
passed, returned, and stored in arrays and structure fields. No other
operation is available on `T`: arithmetic, equality, comparison,
field access, indexing, `print`, `len`, and numeric conversion on a
bare `T` are type errors unless a trait bound grants the operation;
see [Traits](traits.md). Operations also become available on
concrete instantiations through ordinary typed code, for example by
passing `Box OF integer` to a function that reads its `integer` field.

A type parameter must not be declared twice, must be used in the
declaration signature, and must not shadow a builtin type, a structure
type, or an enumeration type. Using an undeclared type parameter is an
unknown-type error. `main` must not be generic. Generic enumerations and
generic implement blocks follow the same rules:
`PRIVATE GENERIC ENUMERATION Outcome WHERE T: typing::AnyType:`,
`GENERIC IMPLEMENT Repeat OF T WHERE T: typing::AnyType:`.

A bound is written `T: Show` in the `WHERE` clause. Bounds combine
with `AND` (`T: Show and Add`) and with `OR` for a closed set of
concrete types (`T: integer or string`) or alternative bounds.
Mixing `AND` and `OR` requires explicit parentheses:
`T: (Show and Eq) or Clone`. A bound may name a module trait
(`T: show::Show`) or a generic trait (`I: Iterator OF integer`).
Inside the declaration, only the bounds every alternative
guarantees grant capability: `T: (Show and Eq) or Clone` grants
none of the three. A bound is checked at every instantiation site:
a generic call, a construction, an enumeration variant, a method call,
and a type annotation naming a bounded structure or enumeration. An abstract
parameter satisfies a bound only when its own bound implies it.
`typing::AnyType` is satisfied by every type and cannot be
implemented by hand.

```freya check
PRIVATE GENERIC STRUCTURE Heap WHERE T: Ord:
    PUBLIC MUTABLE VALUE FIELD items: ARRAY OF T
END STRUCTURE Heap

PRIVATE GENERIC FUNCTION largest(IMMUTABLE VALUE a: T, IMMUTABLE VALUE b: T) WHERE T: Ord RETURNS IMMUTABLE VALUE T:
    RETURN CHOOSE a WHEN a GREATER THAN OR EQUAL b OTHERWISE b
END FUNCTION largest

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(largest OF integer(3, 7))
    print(largest OF string("a", "b"))
END FUNCTION main
```

## Monomorphization and limits

Generic functions and structures are compiled by monomorphization:
each distinct concrete instantiation becomes its own function or
structure layout, named for example `identity OF integer` or
`math::Box OF (Box OF integer)` in `freya disasm` output. Instantiations are
deduplicated across call sites and across modules. Dispatch on a
bounded type parameter is static. Dynamic dispatch uses the
explicit trait object type `SHARED DYNAMIC Trait`, specified in
[Traits](traits.md#trait-objects-dynamic-trait), reached only by
the explicit `AS` conversion; classes, specified in
[Classes](classes.md), are sugar over a structure and its inherent
implement and convert to `SHARED DYNAMIC Trait` with `AS` like
structure values. A generic instantiation is never inferred as a
`SHARED DYNAMIC` type from a concrete argument; the type argument
and the `AS` conversion are both written.

Instantiation is bounded so that recursive generic expansion cannot
hang or crash the compiler: at most 512 distinct instantiations per
program, and type nesting depth at most 32. A definition such as
`PRIVATE GENERIC FUNCTION f(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE integer:` calling `f OF (Box OF T)` exceeds the
depth limit and is a compile-time error.

Memory behavior is identical for generic containers: reference
counting and cycle collection apply to `Box OF (ARRAY OF Node)` exactly as to
a hand-written structure.

---

Previous: [Annotations](annotations.md) | Next: [Traits](traits.md)
