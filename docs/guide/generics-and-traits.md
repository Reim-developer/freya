# Generics and traits

## Generic functions and structures

A function, structure, class, enumeration, implement, method, or trait
declares type parameters with the `generic` keyword and a `where`
clause giving every parameter an explicit bound. The
unconstrained bound is `typing::AnyType` from `std/typing`. Type
arguments are always explicit at call, construction, and
annotation sites; there is no inference to guess what was meant.

```freya run
import std::typing from std as typing

private generic structure Box where T: typing::AnyType:
    public field value: T
end

private generic function identity(value: T) where T: typing::AnyType returns T:
    return value
end

private generic function wrap(value: T) where T: typing::AnyType returns Box<T>:
    return new Box<T>(value: value)
end

private function main() returns void:
    variable boxed: Box<Box<integer>> = wrap<Box<integer>>(new Box<integer>(value: 42))
    print(identity<integer>(boxed.value.value))
    print(identity<string>("freya"))
end
// output:
// 42
// freya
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
import std::typing from std as typing

private generic function show(value: T) where T: typing::AnyType returns void:
    print(value)
end
// error: print
```

## Traits

A trait declares method signatures, required or with a default
body. An `implement Trait for Type` block provides the required
methods. Bounds are written in the `where` clause, `where T: Show`,
combined with `and`, or with `or` for a closed set of concrete
types (`where T: integer or string`); mixing `and` and `or`
requires explicit parentheses.
Dispatch on a bounded `T` is static: a method call resolves at
monomorphization to the concrete implement. Dynamic dispatch is also
available through an explicit trait object type, `dynamic Show`; a
trait name alone is not a type. See
[Trait objects](../reference/traits.md#trait-objects-dynamic-trait).
Classes are sugar over a structure and its inherent implement, and class
values coerce to `dynamic Trait` like structure values; see
[Classes](../reference/classes.md).

```freya run
private trait Show:
    public function show(self: Self) returns string
    public function label(self: Self) returns string:
        return "[" + self.show() + "]"
    end
end

private structure Vec:
    public field x: integer
    public field y: integer
end

implement Show for Vec:
    public function show(self: Vec) returns string:
        return "vec"
    end
end

private generic function describe(value: T) where T: Show returns string:
    return value.label()
end

private function main() returns void:
    print(describe<Vec>(new Vec(x: 1, y: 2)))
end
// output:
// [vec]
```

A bound is checked at every instantiation site. Instantiating with
a type that does not implement the trait is a bound-violation error
naming the type and the bound. A trait may declare supertraits,
as in `trait Named: Show + Eq:`; a bound on `Named` then implies
each supertrait, and implementing `Named` requires implementing
every supertrait for the same receiver. See
[Supertraits](../reference/traits.md#supertraits). There is at most
one implement of a given trait per receiver type in the whole program,
and no orphan rule.

## Operator traits

The builtin traits `Add`, `Sub`, `Mul`, `Div`, `Mod`, `Neg`, `Eq`,
and `Ord` overload operators for structure and enumeration receivers.
`Iterator<Item>` is the iteration protocol and `Hash` bounds map
keys and set elements. Primitive types already implement the
builtin traits, so generic code works over `integer` and `string` too.

```freya run
private structure Vec:
    public field x: integer
    public field y: integer
end

implement Add for Vec:
    public function add(self: Vec, other: Vec) returns Vec:
        return new Vec(x: self.x + other.x, y: self.y + other.y)
    end
end

implement Eq for Vec:
    public function eq(self: Vec, other: Vec) returns boolean:
        return self.x == other.x and self.y == other.y
    end
end

private generic function total(a: T, b: T) where T: Add returns T:
    return a + b
end

private function main() returns void:
    variable a: Vec = new Vec(x: 1, y: 2)
    variable b: Vec = new Vec(x: 3, y: 4)
    print(total<Vec>(a, b).x)
    print(total<integer>(2, 3))
    print(a == new Vec(x: 1, y: 2))
end
// output:
// 4
// 5
// true
```

`Ord` provides `<`, `<=`, `>`, and `>=` through a `cmp` method
returning negative, zero, or positive. Compound assignments
`+=`, `-=`, `*=`, `/=`, and `%=` follow the same implement blocks. `++` and
`--` are not overloaded.

## Generic methods

Methods may declare their own type parameters with `generic` and a
`where` clause; type arguments are written after the method name
at the call site. Implement parameters come first:

```freya run
import std::typing from std as typing

private structure Repeat:
    public field value: integer
end

implement Repeat:
    public generic function peek(self: Repeat, fallback: T) where T: typing::AnyType returns T:
        return fallback
    end
end

private function main() returns void:
    variable repeat: Repeat = new Repeat(value: 1)
    print(repeat.peek<string>("fallback"))
    print(repeat.value)
end
// output:
// fallback
// 1
```

Standard library containers use this form throughout: a heap is
pushed with `heap.push<integer>(3)`, never `heap.push(3)`.

---

Previous: [Structures, enumerations, and pattern matching](data-types.md) | Next: [Iterators and generators](iterators-and-generators.md)
