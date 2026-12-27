# Generics

A function, struct, enum, implement, method, or trait may declare type
parameters in angle brackets after its name. Multiple type
parameters are supported, as in `struct Duo<A, B>:`. Type arguments
may nest: `Box<Box<integer>>`, `identity<integer[]>`, `Box<T>[]`.

```freya run
private struct Duo<A, B>:
    public first: A
    public second: B
end

private function identity<T>(value: T) returns T:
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
type arguments of a generic function or struct is a type error, and
supplying type arguments to a non-generic declaration is a type
error. A generic function used as a value requires explicit type
arguments: `identity<integer>`.

```freya compile-error
private function identity<T>(value: T) returns T:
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
passed, returned, and stored in arrays and struct fields. No other
operation is available on `T`: arithmetic, equality, comparison,
field access, indexing, `print`, `len`, and numeric conversion on a
bare `T` are type errors unless a trait bound grants the operation;
see [Traits](traits.md). Operations also become available on
concrete instantiations through ordinary typed code, for example by
passing `Box<integer>` to a function that reads its `integer` field.

A type parameter must not be declared twice, and must not shadow a
builtin type, a struct type, or an enum type. `main` must not be
generic. Generic enums and generic implement blocks follow the same
rules: `enum Outcome<T>:`, `implement<T> Repeat<T>:`.

Bounds are written `T: Show`, combined with `+`
(`T: Show + Add`), and may name a module trait (`T: show.Show`) or
a generic trait (`I: Iterator<integer>`). Bounds are allowed on
function, struct, enum, implement, method, and trait type parameters. A
bound is checked at every instantiation site: a generic call, a
construction, an enum variant, a method call, and a type
annotation naming a bounded struct or enum. An abstract parameter
satisfies a bound only when its own bounds include the same trait
with equal trait arguments.

```freya check
private struct Heap<T: Ord>:
    public items: T[]
end

private function largest<T: Ord>(a: T, b: T) returns T:
    return a >= b ? a : b
end

private function main() returns void:
    print(largest<integer>(3, 7))
    print(largest<string>("a", "b"))
end
```

## Monomorphization and limits

Generic functions and structs are compiled by monomorphization:
each distinct concrete instantiation becomes its own function or
struct layout, named for example `identity<integer>` or
`math::Box<Box<integer>>` in `freya disasm` output. Instantiations are
deduplicated across call sites and across modules. Dispatch on a
bounded type parameter is static. Dynamic dispatch uses the
explicit trait object type `dynamic Trait`, specified in
[Traits](traits.md#trait-objects-dynamic-trait); classes, specified in
[Classes](classes.md), are sugar over a struct and its inherent
implement and coerce to `dynamic Trait` like struct values.

Instantiation is bounded so that recursive generic expansion cannot
hang or crash the compiler: at most 512 distinct instantiations per
program, and type nesting depth at most 32. A definition such as
`function f<T>(value: T) returns integer:` calling `f<Box<T>>` exceeds the
depth limit and is a compile-time error.

Memory behavior is identical for generic containers: reference
counting and cycle collection apply to `Box<Node[]>` exactly as to
a hand-written struct.

---

Previous: [Annotations](annotations.md) | Next: [Traits](traits.md)
