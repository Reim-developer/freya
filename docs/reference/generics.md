# Generics

A function, struct, enum, impl, method, or trait may declare type
parameters in angle brackets after its name. Multiple type
parameters are supported, as in `struct Duo<A, B>:`. Type arguments
may nest: `Box<Box<int>>`, `identity<int[]>`, `Box<T>[]`.

```freya run
struct Duo<A, B>:
    first: A
    second: B
end

function identity<T>(value: T) -> T:
    return value
end

function main() -> void:
    let pair: Duo<string, int> = Duo<string, int> { first: "freya", second: 7 }
    print(pair.first)
    print(identity<int>(pair.second))
end
# output:
# freya
# 7
```

## Explicit type arguments

Type arguments are always explicit at call, construction, and
annotation sites. There is no type argument inference: omitting the
type arguments of a generic function or struct is a type error, and
supplying type arguments to a non-generic declaration is a type
error. A generic function used as a value requires explicit type
arguments: `identity<int>`.

```freya compile-error
function identity<T>(value: T) -> T:
    return value
end

function main() -> void:
    print(identity(42))
end
# error: type argument
```

Generic methods take explicit type arguments at the call site, impl
parameters first: `heap.push<int>(3)`, `repeat.peek<string, int>(7)`.
Adapter methods are the exception: their element types are inferred
from the receiver and the closure types, and they take no explicit
type arguments. `Option` and `Result` construction takes type
arguments from an annotated context or explicitly; see
[Declarations](declarations.md#structs-enums-aliases-and-constants).

## Checking generic declarations

A generic declaration is type-checked once, with its type parameters
abstract. A value of bare type parameter type `T` may be assigned,
passed, returned, and stored in arrays and struct fields. No other
operation is available on `T`: arithmetic, equality, comparison,
field access, indexing, `print`, `len`, and numeric conversion on a
bare `T` are type errors unless a trait bound grants the operation;
see [Traits](traits.md). Operations also become available on
concrete instantiations through ordinary typed code, for example by
passing `Box<int>` to a function that reads its `int` field.

A type parameter must not be declared twice, and must not shadow a
builtin type, a struct type, or an enum type. `main` must not be
generic. Generic enums and generic impl blocks follow the same
rules: `enum Outcome<T>:`, `impl<T> Repeat<T>:`.

Bounds are written `T: Show`, combined with `+`
(`T: Show + Add`), and may name a module trait (`T: show.Show`) or
a generic trait (`I: Iterator<int>`). Bounds are allowed on
function, struct, enum, impl, method, and trait type parameters. A
bound is checked at every instantiation site: a generic call, a
struct literal, an enum variant, a method call, and a type
annotation naming a bounded struct or enum. An abstract parameter
satisfies a bound only when its own bounds include the same trait
with equal trait arguments.

```freya check
struct Heap<T: Ord>:
    items: T[]
end

function largest<T: Ord>(a: T, b: T) -> T:
    return a >= b ? a : b
end

function main() -> void:
    print(largest<int>(3, 7))
    print(largest<string>("a", "b"))
end
```

## Monomorphization and limits

Generic functions and structs are compiled by monomorphization:
each distinct concrete instantiation becomes its own function or
struct layout, named for example `identity<int>` or
`math.Box<Box<int>>` in `freya disasm` output. Instantiations are
deduplicated across call sites and across modules. Dispatch on a
bounded type parameter is static. Dynamic dispatch uses the
explicit trait object type `dyn Trait`, specified in
[Traits](traits.md#trait-objects-dyn-trait); classes, specified in
[Classes](classes.md), are sugar over a struct and its inherent
impl and coerce to `dyn Trait` like struct values.

Instantiation is bounded so that recursive generic expansion cannot
hang or crash the compiler: at most 512 distinct instantiations per
program, and type nesting depth at most 32. A definition such as
`function f<T>(value: T) -> int:` calling `f<Box<T>>` exceeds the
depth limit and is a compile-time error.

Memory behavior is identical for generic containers: reference
counting and cycle collection apply to `Box<Node[]>` exactly as to
a hand-written struct.

---

Previous: [Declarations](declarations.md) | Next: [Traits](traits.md)
