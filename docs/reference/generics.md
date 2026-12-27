# Generics

A function, structure, class, enumeration, implement, method, or trait declares
type parameters with the `generic` keyword and a `where` clause.
The modifier order is visibility, `generic`, then `overload`,
`asynchronous`, or `generator`, then `function`; an implement writes
`generic implement` with no visibility. Every type parameter is
declared by a `where` entry with an explicit bound, and a generic
declaration without a `where` clause, or a `where` clause without
`generic`, is an error. The explicitly unconstrained bound is
`typing::AnyType` from `std/typing`, imported with
`import std::typing from std as typing`; every type satisfies it and
it grants no capability. Type arguments at use sites stay in angle
brackets and may nest: `Box<Box<integer>>`, `identity<integer[]>`,
`Box<T>[]`.

```freya run
import std::typing from std as typing

private generic structure Duo where A: typing::AnyType, B: typing::AnyType:
    public field first: A
    public field second: B
end

private generic function identity(value: T) where T: typing::AnyType returns T:
    return value
end

private function main() returns void:
    variable pair: Duo<string, integer> = new Duo<string, integer>(first: "freya", second: 7)
    print(pair.first)
    print(identity<integer>(pair.second))
end
// output:
// freya
// 7
```

## Explicit type arguments

Type arguments are always explicit at call, construction, and
annotation sites. There is no type argument inference: omitting the
type arguments of a generic function or structure is a type error, and
supplying type arguments to a non-generic declaration is a type
error. A generic function used as a value requires explicit type
arguments: `identity<integer>`.

```freya compile-error
import std::typing from std as typing

private generic function identity(value: T) where T: typing::AnyType returns T:
    return value
end

private function main() returns void:
    print(identity(42))
end
// error: type argument
```

Generic methods take explicit type arguments at the call site, implement
parameters first: `heap.push<integer>(3)`, `repeat.peek<string,
integer>(7)`. The exceptions to explicit type arguments are stated once
in [Types](types.md#inference-exceptions).

## Checking generic declarations

A generic declaration is type-checked once, with its type parameters
abstract. A value of bare type parameter type `T` may be assigned,
passed, returned, and stored in arrays and structure fields. No other
operation is available on `T`: arithmetic, equality, comparison,
field access, indexing, `print`, `len`, and numeric conversion on a
bare `T` are type errors unless a trait bound grants the operation;
see [Traits](traits.md). Operations also become available on
concrete instantiations through ordinary typed code, for example by
passing `Box<integer>` to a function that reads its `integer` field.

A type parameter must not be declared twice, must be used in the
declaration signature, and must not shadow a builtin type, a structure
type, or an enumeration type. Using an undeclared type parameter is an
unknown-type error. `main` must not be generic. Generic enumerations and
generic implement blocks follow the same rules:
`private generic enumeration Outcome where T: typing::AnyType:`,
`generic implement Repeat<T> where T: typing::AnyType:`.

A bound is written `T: Show` in the `where` clause. Bounds combine
with `and` (`T: Show and Add`) and with `or` for a closed set of
concrete types (`T: integer or string`) or alternative bounds.
Mixing `and` and `or` requires explicit parentheses:
`T: (Show and Eq) or Clone`. A bound may name a module trait
(`T: show::Show`) or a generic trait (`I: Iterator<integer>`).
Inside the declaration, only the bounds every alternative
guarantees grant capability: `T: (Show and Eq) or Clone` grants
none of the three. A bound is checked at every instantiation site:
a generic call, a construction, an enumeration variant, a method call,
and a type annotation naming a bounded structure or enumeration. An abstract
parameter satisfies a bound only when its own bound implies it.
`typing::AnyType` is satisfied by every type and cannot be
implemented by hand.

```freya check
private generic structure Heap where T: Ord:
    public field items: T[]
end

private generic function largest(a: T, b: T) where T: Ord returns T:
    return a >= b ? a : b
end

private function main() returns void:
    print(largest<integer>(3, 7))
    print(largest<string>("a", "b"))
end
```

## Monomorphization and limits

Generic functions and structures are compiled by monomorphization:
each distinct concrete instantiation becomes its own function or
structure layout, named for example `identity<integer>` or
`math::Box<Box<integer>>` in `freya disasm` output. Instantiations are
deduplicated across call sites and across modules. Dispatch on a
bounded type parameter is static. Dynamic dispatch uses the
explicit trait object type `dynamic Trait`, specified in
[Traits](traits.md#trait-objects-dynamic-trait); classes, specified in
[Classes](classes.md), are sugar over a structure and its inherent
implement and coerce to `dynamic Trait` like structure values.

Instantiation is bounded so that recursive generic expansion cannot
hang or crash the compiler: at most 512 distinct instantiations per
program, and type nesting depth at most 32. A definition such as
`private generic function f(value: T) where T: typing::AnyType returns integer:` calling `f<Box<T>>` exceeds the
depth limit and is a compile-time error.

Memory behavior is identical for generic containers: reference
counting and cycle collection apply to `Box<Node[]>` exactly as to
a hand-written structure.

---

Previous: [Annotations](annotations.md) | Next: [Traits](traits.md)
