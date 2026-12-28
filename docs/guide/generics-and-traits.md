# Generics and traits

## Generic functions and structures

A function, structure, class, enumeration, implement, method, or trait
declares type parameters with the `GENERIC` keyword and a `WHERE`
clause giving every parameter an explicit bound. The
unconstrained bound is `typing::AnyType` from `std/typing`. Type
arguments are always explicit at call, construction, and
annotation sites; there is no inference to guess what was meant.

```freya run
IMPORT std::typing FROM std AS typing

PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:
    PUBLIC FIELD value: T
END STRUCTURE Box

PRIVATE GENERIC FUNCTION identity(value: T) WHERE T: typing::AnyType RETURNS T:
    RETURN value
END FUNCTION identity

PRIVATE GENERIC FUNCTION wrap(value: T) WHERE T: typing::AnyType RETURNS Box OF T:
    RETURN NEW Box OF T(value: value)
END FUNCTION wrap

PRIVATE FUNCTION main() RETURNS void:
    VARIABLE boxed: Box OF (Box OF integer) = wrap OF (Box OF integer)(NEW Box OF integer(value: 42))
    print(identity OF integer(boxed.value.value))
    print(identity OF string("freya"))
END FUNCTION main
```

**Results**

```text
42
freya
```

Omitting the type arguments of a generic declaration is a type
error, and so is supplying them to a non-generic one. Compilation
is by monomorphization: each distinct concrete instantiation
becomes its own function or structure layout, deduplicated across call
sites and modules.

A bare type parameter `T` may be assigned, passed, returned, and
stored. Nothing else is available on it: arithmetic, equality,
field access, and `print` on a bare `T` are type errors unless a
trait bound grants the operation.

```freya compile-error
IMPORT std::typing FROM std AS typing

PRIVATE GENERIC FUNCTION show(value: T) WHERE T: typing::AnyType RETURNS void:
    print(value)
END FUNCTION show
```

**Error**

```text
print
```

## Traits

A trait declares method signatures, required or with a default
body. An `IMPLEMENT Trait FOR Type` block provides the required
methods. Bounds are written in the `WHERE` clause, `WHERE T: Show`,
combined with `AND`, or with `OR` for a closed set of concrete
types (`WHERE T: integer OR string`); mixing `AND` and `OR`
requires explicit parentheses.
Dispatch on a bounded `T` is static: a method call resolves at
monomorphization to the concrete implement. Dynamic dispatch is also
available through an explicit trait object type, `DYNAMIC Show`; a
trait name alone is not a type. See
[Trait objects](../reference/traits.md#trait-objects-dynamic-trait).
Classes are sugar over a structure and its inherent implement, and class
values coerce to `DYNAMIC Trait` like structure values; see
[Classes](../reference/classes.md).

```freya run
PRIVATE TRAIT Show:
    PUBLIC FUNCTION show(SELF: SELF) RETURNS string
    PUBLIC FUNCTION label(SELF: SELF) RETURNS string:
        RETURN "[" + SELF.show() + "]"
    END FUNCTION label
END TRAIT Show

PRIVATE STRUCTURE Vec:
    PUBLIC FIELD x: integer
    PUBLIC FIELD y: integer
END STRUCTURE Vec

IMPLEMENT Show FOR Vec:
    PUBLIC FUNCTION show(SELF: Vec) RETURNS string:
        RETURN "vec"
    END FUNCTION show
END IMPLEMENT Vec

PRIVATE GENERIC FUNCTION describe(value: T) WHERE T: Show RETURNS string:
    RETURN value.label()
END FUNCTION describe

PRIVATE FUNCTION main() RETURNS void:
    print(describe OF Vec(NEW Vec(x: 1, y: 2)))
END FUNCTION main
```

**Results**

```text
[vec]
```

A bound is checked at every instantiation site. Instantiating with
a type that does not implement the trait is a bound-violation error
naming the type and the bound. A trait may declare supertraits,
as in `TRAIT Named: Show + Eq:`; a bound on `Named` then implies
each supertrait, and implementing `Named` requires implementing
every supertrait for the same receiver. See
[Supertraits](../reference/traits.md#supertraits). There is at most
one implement of a given trait per receiver type in the whole program,
and no orphan rule.

## Operator traits

The builtin traits `Add`, `Sub`, `Mul`, `Div`, `Mod`, `Neg`, `Eq`,
and `Ord` overload operators for structure and enumeration receivers.
`Iterator OF Item` is the iteration protocol and `Hash` bounds map
keys and set elements. Primitive types already implement the
builtin traits, so generic code works over `integer` and `string` too.

```freya run
PRIVATE STRUCTURE Vec:
    PUBLIC FIELD x: integer
    PUBLIC FIELD y: integer
END STRUCTURE Vec

IMPLEMENT Add FOR Vec:
    PUBLIC FUNCTION add(SELF: Vec, other: Vec) RETURNS Vec:
        RETURN NEW Vec(x: SELF.x + other.x, y: SELF.y + other.y)
    END FUNCTION add
END IMPLEMENT Vec

IMPLEMENT Eq FOR Vec:
    PUBLIC FUNCTION eq(SELF: Vec, other: Vec) RETURNS boolean:
        RETURN SELF.x EQUAL other.x AND SELF.y EQUAL other.y
    END FUNCTION eq
END IMPLEMENT Vec

PRIVATE GENERIC FUNCTION total(a: T, b: T) WHERE T: Add RETURNS T:
    RETURN a + b
END FUNCTION total

PRIVATE FUNCTION main() RETURNS void:
    VARIABLE a: Vec = NEW Vec(x: 1, y: 2)
    VARIABLE b: Vec = NEW Vec(x: 3, y: 4)
    print(total OF Vec(a, b).x)
    print(total OF integer(2, 3))
    print(a EQUAL NEW Vec(x: 1, y: 2))
END FUNCTION main
```

**Results**

```text
4
5
true
```

`Ord` provides `LESS THAN`, `LESS THAN OR EQUAL`, `GREATER THAN`,
and `GREATER THAN OR EQUAL` through a `cmp` method returning
negative, zero, or positive. There are no compound assignment
operators: `BIND count + 1 TO count` states the update in full.

## Generic methods

Methods may declare their own type parameters with `GENERIC` and a
`WHERE` clause; type arguments are written after the method name
at the call site. Implement parameters come first:

```freya run
IMPORT std::typing FROM std AS typing

PRIVATE STRUCTURE Repeat:
    PUBLIC FIELD value: integer
END STRUCTURE Repeat

IMPLEMENT Repeat:
    PUBLIC GENERIC FUNCTION peek(SELF: Repeat, fallback: T) WHERE T: typing::AnyType RETURNS T:
        RETURN fallback
    END FUNCTION peek
END IMPLEMENT Repeat

PRIVATE FUNCTION main() RETURNS void:
    VARIABLE repeat: Repeat = NEW Repeat(value: 1)
    print(repeat.peek OF string("fallback"))
    print(repeat.value)
END FUNCTION main
```

**Results**

```text
fallback
1
```

Standard library containers use this form throughout: a heap is
pushed with `heap.push OF integer(3)`, never `heap.push(3)`.

---

Previous: [Structures, enumerations, and pattern matching](data-types.md) | Next: [Iterators and generators](iterators-and-generators.md)
