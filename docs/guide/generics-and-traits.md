# Generics and traits

## Generic functions and structs

A function, struct, enum, implement, or trait may declare type
parameters in angle brackets. Type arguments are always explicit at
call, construction, and annotation sites; there is no inference to
guess what was meant.

```freya run
private struct Box<T>:
    public value: T
end

private function identity<T>(value: T) returns T:
    return value
end

private function wrap<T>(value: T) returns Box<T>:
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
becomes its own function or struct layout, deduplicated across call
sites and modules.

A bare type parameter `T` may be assigned, passed, returned, and
stored. Nothing else is available on it: arithmetic, equality,
field access, and `print` on a bare `T` are type errors unless a
trait bound grants the operation.

```freya compile-error
private function show<T>(value: T) returns void:
    print(value)
end
// error: print
```

## Traits

A trait declares method signatures, required or with a default
body. An `implement Trait for Type` block provides the required
methods. Bounds are written `T: Show` and combined with `+`.
Dispatch on a bounded `T` is static: a method call resolves at
monomorphization to the concrete implement. Dynamic dispatch is also
available through an explicit trait object type, `dynamic Show`; a
trait name alone is not a type. See
[Trait objects](../reference/traits.md#trait-objects-dynamic-trait).
Classes are sugar over a struct and its inherent implement, and class
values coerce to `dynamic Trait` like struct values; see
[Classes](../reference/classes.md).

```freya run
private trait Show:
    public function show(self: Self) returns string
    public function label(self: Self) returns string:
        return "[" + self.show() + "]"
    end
end

private struct Vec:
    public x: integer
    public y: integer
end

implement Show for Vec:
    public function show(self: Vec) returns string:
        return "vec"
    end
end

private function describe<T: Show>(value: T) returns string:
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
and `Ord` overload operators for struct and enum receivers.
`Iterator<Item>` is the iteration protocol and `Hash` bounds map
keys and set elements. Primitive types already implement the
builtin traits, so generic code works over `integer` and `string` too.

```freya run
private struct Vec:
    public x: integer
    public y: integer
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

private function total<T: Add>(a: T, b: T) returns T:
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

Methods may declare their own type parameters, written after the
method name at the call site. Implement parameters come first:

```freya run
private struct Repeat:
    public value: integer
end

implement Repeat:
    public function peek<T>(self: Repeat, fallback: T) returns T:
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

Previous: [Structs, enums, and pattern matching](data-types.md) | Next: [Iterators and generators](iterators-and-generators.md)
