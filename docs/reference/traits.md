# Traits

## Declaring traits

A trait declares method signatures whose first parameter is `SELF: SELF`
or `MUTABLE VALUE SELF: SELF`. A signature without a body is a
required method; a method with a body is a default method that an implement
may override. Default methods are checked once against `SELF` bounded by
the trait itself, so they may call other methods of the same trait on
`SELF` but not inherent methods of any concrete type. A trait may
declare type parameters (`PRIVATE GENERIC TRAIT Convert WHERE T: typing::AnyType:`) and may be empty (a marker
trait). Trait methods declare no type parameters of their own, and
neither trait signatures nor trait implement methods take default or variadic
parameters.

```freya run
PRIVATE TRAIT Show:
    PUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string

    PUBLIC FUNCTION label(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string:
        RETURN "[" + SELF.show() + "]"
      END FUNCTION label
END TRAIT Show

PRIVATE STRUCTURE Vec:
    PUBLIC MUTABLE VALUE FIELD x: integer
    PUBLIC MUTABLE VALUE FIELD y: integer
END STRUCTURE Vec

IMPLEMENT Show FOR Vec:
    PUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Vec) RETURNS IMMUTABLE VALUE string:
        RETURN "vec"
      END FUNCTION show
END IMPLEMENT Vec

PRIVATE GENERIC FUNCTION describe(IMMUTABLE VALUE value: T) WHERE T: Show RETURNS IMMUTABLE VALUE string:
    RETURN value.label()
END FUNCTION describe

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(describe OF Vec(NEW Vec(x: 1, y: 2)))
END FUNCTION main
```

**Results**

```text
[vec]
```

## Implementing traits

`IMPLEMENT Trait FOR Type:` implements a trait for a structure,
enumeration, `ARRAY`, `Map`, or `Set` receiver;
`GENERIC IMPLEMENT Show FOR Box OF T WHERE T: Show:` implements it
generically for a structure, with the receiver applying the implement
parameters in order. A container receiver is an exact type pattern:
`IMPLEMENT Show FOR ARRAY OF integer`,
`GENERIC IMPLEMENT Show FOR SHARED ARRAY OF T WHERE T: typing::AnyType:`,
`GENERIC IMPLEMENT Show FOR Map OF K TO V WHERE K: Hash, V: typing::AnyType:`,
and the corresponding bare and `SHARED` `Set` forms are distinct
receivers. Every generic implement parameter must occur in the
container receiver pattern, so the receiver determines it; a repeated
parameter must bind the same type at every occurrence, and nested
forms match exactly at every level. An alias receiver expands to its
target form and closes with the alias name, as in
`IMPLEMENT Show FOR Ints:` and `END IMPLEMENT Ints` for
`TYPE Ints = SHARED ARRAY OF integer`; the other container forms
close with `END IMPLEMENT ARRAY`, `END IMPLEMENT Map`, or
`END IMPLEMENT Set`.

The bare and `SHARED` forms of one container may implement the same
trait at once. Direct dispatch, a generic bound, a supertrait
requirement, `Convert`, an operator trait, `Iterator`, `FOR`
iteration, and conversion with `AS SHARED DYNAMIC Trait` all
select the exact receiver form.
There is no fallback from one form to the other: when only the bare
form implements a trait, using the `SHARED` form is a plain error
naming the `SHARED` type, and the reverse is a plain error naming the
bare type. A `MUTABLE VALUE SELF` method writes back to a bare
receiver binding only; through a `SHARED` receiver, and through a
trait object wrapping that `SHARED` value, every alias observes the
mutation.

The implement must provide every required method with exactly the
trait signature (with `SELF` replaced by the receiver and trait
parameters by the implement trait arguments) and no method the trait
does not declare. There is at most one implement of a given trait per
structure or enumeration receiver declaration, even with different
trait arguments. For a container, two implements of one trait are a
duplicate when their receiver patterns can match one type in the same
form, including a generic pattern beside a concrete receiver it
covers; concrete receivers with different element, key, or value
types coexist, and the bare and `SHARED` forms coexist. A type
cannot implement `Iterator OF integer` and `Iterator OF string` for
the same exact receiver form at once. `Convert` is the one exception
to the one-implement rule, because `AS` states the target: a receiver
may implement `typing::Convert OF Fahrenheit` and
`typing::Convert OF string` at once, and each `AS` runs the implement
for its written target. Two Convert implements that could convert
the same source form to the same target are a duplicate-implement
error, including overlapping generic implements such as
`Convert OF T FOR Box OF T` beside `Convert OF integer FOR Box OF T`
and the same overlap in one container form; bare and `SHARED`
Convert implements to one target coexist. An unqualified `convert()`
call on a receiver that converts to more than one target is
ambiguous; state the target with `AS`. A type parameter may carry
Convert bounds for several targets, written
`WHERE T: (typing::Convert OF integer) AND (typing::Convert OF string)`,
and a trait may declare Convert supertraits for several targets.
There is no orphan rule: an implement may live in any module, and the
duplicate check is program-wide. A trait implement for a primitive
type, a tuple, a function type, or a `SHARED DYNAMIC` type is an
error; primitives already implement the builtin traits below. An
inherent implement names the same receiver forms, structure,
enumeration, or exact bare or `SHARED` container pattern; see
[Declarations](declarations.md#implement-blocks-and-methods).
Method resolution is inherent first, then trait, then core, so
an inherent container method shadows a trait or core method of
the same name.

```freya run
PRIVATE TRAIT Show:
    PUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string
END TRAIT Show

IMPLEMENT Show FOR ARRAY OF integer:
    PUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY OF integer) RETURNS IMMUTABLE VALUE string:
        RETURN "bare"
      END FUNCTION show
END IMPLEMENT ARRAY

IMPLEMENT Show FOR SHARED ARRAY OF integer:
    PUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE string:
        RETURN "shared"
      END FUNCTION show
END IMPLEMENT ARRAY

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1 END
    IMMUTABLE VALUE VARIABLE ys: SHARED ARRAY OF integer = xs AS SHARED ARRAY OF integer
    print(xs.show())
    print(ys.show())
    IMMUTABLE VALUE VARIABLE shown: SHARED DYNAMIC Show = ys AS SHARED DYNAMIC Show
    print(shown.show())
END FUNCTION main
```

**Results**

```text
bare
shared
shared
```

Bounds are checked at every instantiation site. Instantiating with
a type that does not implement the trait is a bound-violation error
naming the type and the bound.

Dispatch on a bounded `T` is static: a method call resolves at
monomorphization to the concrete implement. A trait name alone is not a
type (`IMMUTABLE VALUE VARIABLE x: Show` is a type error); dynamic dispatch uses an
explicit trait object type, `SHARED DYNAMIC Show`, covered in
[Trait objects](#trait-objects-dynamic-trait).

## Supertraits

`TRAIT Named: Show + Eq:` declares supertraits. A bound on `Named`
implies each supertrait: `T: Named` may call `Show` and `Eq`
methods and satisfies a `Show` bound, with supertrait type
arguments substituted (`PRIVATE GENERIC TRAIT Convert WHERE T: typing::AnyType: Iterator OF T:`). An implement
of `Named` requires an implement of every supertrait for the same
exact receiver form; a missing supertrait implement is an error at
the implement.
Default methods of `Named` may call supertrait methods on `SELF`.
Supertrait declarations must not cycle, and a method name provided
by two different traits in the supertrait closure (or by the trait
itself and a supertrait) is an error, because an unqualified call
could not choose; a diamond reaching the same trait with the same
arguments is one provider, not a collision.

```freya run
PRIVATE TRAIT Show:
    PUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string
END TRAIT Show

PRIVATE TRAIT Named: Show:
    PUBLIC FUNCTION name(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string

    PUBLIC FUNCTION describe(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string:
        RETURN SELF.name() + "=" + SELF.show()
      END FUNCTION describe
END TRAIT Named

PRIVATE STRUCTURE Tag:
    PUBLIC MUTABLE VALUE FIELD text: string
END STRUCTURE Tag

IMPLEMENT Show FOR Tag:
    PUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Tag) RETURNS IMMUTABLE VALUE string:
        RETURN SELF.text
      END FUNCTION show
END IMPLEMENT Tag

IMPLEMENT Named FOR Tag:
    PUBLIC FUNCTION name(IMMUTABLE VALUE SELF: Tag) RETURNS IMMUTABLE VALUE string:
        RETURN "tag"
      END FUNCTION name
END IMPLEMENT Tag

PRIVATE GENERIC FUNCTION render(IMMUTABLE VALUE value: T) WHERE T: Named RETURNS IMMUTABLE VALUE string:
    RETURN value.describe() + " " + value.show()
END FUNCTION render

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(render OF Tag(NEW Tag(text: "x")))
END FUNCTION main
```

**Results**

```text
tag=x x
```

## Trait objects: dynamic Trait

`SHARED DYNAMIC Show` is a trait object type: a concrete value plus a vtable
of the trait's methods (supertrait methods first, in supertrait
declaration order, then the trait's own). Conversion to a trait
object is explicit only, written with `AS`:
`value AS SHARED DYNAMIC Show` boxes the value once, and copying
the result aliases the same shared object. An expected
`SHARED DYNAMIC` type never converts a value: a declaration,
`BIND` statement, return, argument, structure field, array, map,
set, or tuple element, conditional branch, match arm, enumeration
payload, property assignment, or channel send holding a concrete,
bounded, subtrait, or iterable value where `SHARED DYNAMIC Trait`
is expected is a plain type mismatch naming the expected and
actual types. The value must implement the trait; a missing
implement is an error naming the type and trait. A bounded type
parameter converts when its bound proves the trait
(`value AS SHARED DYNAMIC Show` for `T: Show`), a
`SHARED DYNAMIC Named` value converts to `SHARED DYNAMIC Show`
when `Show` is a supertrait of `Named`, aliasing the same object,
and any iterable value converts to
`value AS SHARED DYNAMIC Iterator OF T`, including a generator
`Iterator OF T`. A container converts to a trait object through the
implement for its exact bare or `SHARED` form. For
`SHARED DYNAMIC Iterator OF T`, an exact-form `Iterator OF T`
implement on the container supplies the vtable; without one, the
iterable conversion supplies the builtin container iterator. Converting a trait object to itself is a
redundant-conversion error, as is converting to an unrelated
trait. The conversion is recognized by the checker: a user
`Convert` implement cannot replace it. Containers are invariant:
`ARRAY OF Vec` does not convert to
`ARRAY OF (SHARED DYNAMIC Show)`; convert each element with `AS`
in the literal. A `SHARED DYNAMIC Iterator OF T` is itself iterable and
takes iterator adapters, and a trait object satisfies its own
trait bound, so `SHARED DYNAMIC Iterator OF integer` can instantiate a parameter
bounded `WHERE I: Iterator OF integer`.

Only trait methods are accessible through a `SHARED DYNAMIC` value; field access is
an error. A `MUTABLE VALUE SELF` method still requires a mutable
place receiver, under the same rules as a concrete receiver.

A `SHARED DYNAMIC` value is a shared heap object: copying it aliases
the same concrete value, so a `MUTABLE VALUE SELF` call through one
alias is visible through every alias. This is the one place the structure
copy semantics do not apply; it is also what makes cycles through a
`SHARED DYNAMIC` value collectable by the ordinary cycle collector.
A bare `DYNAMIC Trait` does not name a type.

Object safety: a trait can be used with `SHARED DYNAMIC` only when every
method in its supertrait closure mentions `SELF` solely as the
receiver. A method taking `SELF` as another parameter or
returning `SELF` is diagnosed with the method and the reason,
because the concrete type behind a trait object is unknown at the
call site. That excludes `Add`, `Eq`, `Ord`, `Neg`, and the other
operator traits. `SHARED DYNAMIC Hash` is excluded because the `hash` method
is not callable. A marker trait with no methods is allowed; its
vtable is empty.

```freya run
PRIVATE TRAIT Show:
    PUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string
END TRAIT Show

PRIVATE STRUCTURE Tag:
    PUBLIC MUTABLE VALUE FIELD text: string
END STRUCTURE Tag

PRIVATE STRUCTURE Counter:
    PUBLIC MUTABLE VALUE FIELD n: integer
END STRUCTURE Counter

IMPLEMENT Show FOR Tag:
    PUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Tag) RETURNS IMMUTABLE VALUE string:
        RETURN SELF.text
      END FUNCTION show
END IMPLEMENT Tag

IMPLEMENT Show FOR Counter:
    PUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Counter) RETURNS IMMUTABLE VALUE string:
        RETURN "counter"
      END FUNCTION show
END IMPLEMENT Counter

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE items: ARRAY OF (SHARED DYNAMIC Show) = ARRAY NEW Tag(text: "a") AS SHARED DYNAMIC Show, NEW Counter(n: 2) AS SHARED DYNAMIC Show END
    FOR IMMUTABLE VALUE item: SHARED DYNAMIC Show IN items:
        print(item.show())
      END
END FUNCTION main
```

**Results**

```text
a
counter
```

## Builtin traits

The builtin traits are `Add`, `Sub`, `Mul`, `Div`, `Mod`
(`add`/`sub`/`mul`/`DIV`/`mod(IMMUTABLE VALUE SELF, IMMUTABLE VALUE other) RETURNS IMMUTABLE VALUE SELF`), `Neg` (`neg(IMMUTABLE VALUE SELF) RETURNS IMMUTABLE VALUE SELF`), `Eq` (`eq(IMMUTABLE VALUE SELF, IMMUTABLE VALUE other) RETURNS IMMUTABLE VALUE boolean`), `Ord` (`cmp(IMMUTABLE VALUE SELF, IMMUTABLE VALUE other) RETURNS IMMUTABLE VALUE integer`, returning negative, zero, or positive), `Iterator OF Item`
(`next(MUTABLE VALUE SELF) RETURNS IMMUTABLE VALUE Maybe OF Item`), and `Hash`, a marker
bound for map keys and set elements whose `hash` method is not callable
and which cannot be implemented. Their names are reserved and cannot be
redeclared.

Implementing them overloads the operators `+ - * / %`, unary `-`,
`EQUAL` and `NOT EQUAL` (through `Eq`), and `LESS THAN`,
`LESS THAN OR EQUAL`, `GREATER THAN`, and `GREATER THAN OR EQUAL`
(through `Ord.cmp` compared with zero) for structure, enumeration,
and exact-form container receivers, including on a bounded abstract
receiver. The two operands of a binary operator trait call have the
same exact type, so an `Eq` implement for `ARRAY OF integer` governs
bare-to-bare equality and an `Eq` implement for
`SHARED ARRAY OF integer` governs shared-to-shared equality;
bare-to-shared `EQUAL` and `NOT EQUAL` remain builtin contents
equality because the operand forms differ. Without an `Eq`
implement, same-form container equality is also builtin contents
equality, and the `Eq` bound is satisfied by a container whose
element or value type satisfies `Eq`. Builtin scalar, string, and
range semantics keep precedence: trait operators apply only to
structure, enumeration, container, and abstract receivers with an
implement, so an `Eq` implement on a scalar-payload enumeration
replaces the builtin enumeration equality.

Primitive types implement the builtin traits as builtin implement blocks:
`integer` and `float` implement `Add`, `Sub`, `Mul`, `Div`, `Neg`,
`Eq`, and `Ord`, and `integer` also `Mod`; `string` implements `Add`,
`Eq`, and `Ord`; `boolean` and `range` implement `Eq`. So
`total OF integer(2, 3)` satisfies a `WHERE T: Add` bound, and the trait
methods are callable directly: `5.add(2)`, `5.cmp(3)`.

```freya run
PRIVATE STRUCTURE Vec:
    PUBLIC MUTABLE VALUE FIELD x: integer
    PUBLIC MUTABLE VALUE FIELD y: integer
END STRUCTURE Vec

IMPLEMENT Ord FOR Vec:
    PUBLIC FUNCTION cmp(IMMUTABLE VALUE SELF: Vec, IMMUTABLE VALUE other: Vec) RETURNS IMMUTABLE VALUE integer:
        IF SELF.x NOT EQUAL other.x:
            RETURN CHOOSE -1 WHEN SELF.x LESS THAN other.x OTHERWISE 1
          END

        RETURN CHOOSE -1 WHEN SELF.y LESS THAN other.y OTHERWISE (CHOOSE 1 WHEN SELF.y GREATER THAN other.y OTHERWISE 0)
      END FUNCTION cmp
END IMPLEMENT Vec

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE a: Vec = NEW Vec(x: 1, y: 2)
    IMMUTABLE VALUE VARIABLE b: Vec = NEW Vec(x: 3, y: 4)
    print(a LESS THAN b)
    print(a.cmp(b))
    print(5.add(2))
    print(5.cmp(3))
END FUNCTION main
```

**Results**

```text
true
-1
7
1
```

## The iterator protocol

`FOR IMMUTABLE VALUE x: T IN iterable:` accepts an array, a string, a range, a map,
a set, an `Iterator OF T` value, or a user iterator: a structure or enumeration
implementing `Iterator OF T`, or a value of abstract type bounded by
`Iterator OF T`. An inherent `next` method alone does not make a type
iterable. A container may implement `Iterator OF Item` in either
form; `next()`, an `Iterator` bound, dynamic Iterator conversion,
and `FOR` over the container use that exact-form implement. The
loop variable type is the implement `Item`, which need not be the
container element type. A named container advances in place
through `MUTABLE VALUE SELF` write-back, so the binding must be
mutable; a temporary container is owned by the loop. A form with
no `Iterator` implement keeps builtin container iteration: a bare
implement never captures a `SHARED` loop, and the reverse. A
`REFERENCE` loop variable aliases array element places and is
therefore available only under builtin array iteration, never
through an implement. Iterator adapters on a container
(`map`, `filter`, and the rest) dispatch the same exact-form
implement: the adapter element type is the implement `Item`,
`next` runs on the value the adapter owns, so a bare source
binding does not advance, while a `SHARED` source drains
through its shell and every alias observes it. The `zip`
argument dispatches its own exact-form implement the same
way. A form with no `Iterator` implement keeps builtin
snapshot iteration under adapters as under `FOR`. A generic
iterator takes its type arguments
from the receiver pattern; `next` must not declare its own type
parameters.

Adapters are methods on arrays, strings, ranges, maps, sets,
`Iterator OF T`, and user iterators. A container form with an
exact-form `Iterator` implement adapts through that implement;
without one, map adapters iterate `(K, V)` entry tuples and set
adapters iterate elements, both over a snapshot taken when the
adapter is created. The transforming
adapters are lazy. Their signatures are in
[Core methods](../stdlib/core-methods.md#iterator-adapters).

---

Previous: [Generics](generics.md) | Next: [Classes](classes.md)
