# Traits

## Declaring traits

A trait declares method signatures whose first parameter is `self: Self`
or `mutable variable self: Self`. A signature without a body is a
required method; a method with a body is a default method that an implement
may override. Default methods are checked once against `Self` bounded by
the trait itself, so they may call other methods of the same trait on
`self` but not inherent methods of any concrete type. A trait may
declare type parameters (`private generic trait Convert where T: typing::AnyType:`) and may be empty (a marker
trait). Trait methods declare no type parameters of their own, and
neither trait signatures nor trait implement methods take default or variadic
parameters.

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

## Implementing traits

`implement Trait for Type:` implements a trait for a structure or enumeration
receiver; `generic implement Show for Box<T> where T: Show:` implements it
generically, with the receiver applying the implement parameters in
order. The implement must provide every required method with exactly the
trait signature (with `Self` replaced by the receiver and trait
parameters by the implement trait arguments) and no method the trait
does not declare. There is at most one implement of a given trait per
receiver declaration, even with different trait arguments: a second
implement is a duplicate-implement error, so a type cannot implement
`Iterator<integer>` and `Iterator<string>` at once. There is no orphan
rule: an implement may live in any module, and the duplicate check is
program-wide. A trait implement for a primitive type is an error;
primitives already implement the builtin traits below.

Bounds are checked at every instantiation site. Instantiating with
a type that does not implement the trait is a bound-violation error
naming the type and the bound.

Dispatch on a bounded `T` is static: a method call resolves at
monomorphization to the concrete implement. A trait name alone is not a
type (`variable x: Show` is a type error); dynamic dispatch uses an
explicit trait object type, `dynamic Show`, covered in
[Trait objects](#trait-objects-dynamic-trait).

## Supertraits

`trait Named: Show + Eq:` declares supertraits. A bound on `Named`
implies each supertrait: `T: Named` may call `Show` and `Eq`
methods and satisfies a `Show` bound, with supertrait type
arguments substituted (`private generic trait Convert where T: typing::AnyType: Iterator<T>:`). An implement
of `Named` requires an implement of every supertrait for the same
receiver; a missing supertrait implement is an error at the implement.
Default methods of `Named` may call supertrait methods on `self`.
Supertrait declarations must not cycle, and a method name provided
by two different traits in the supertrait closure (or by the trait
itself and a supertrait) is an error, because an unqualified call
could not choose; a diamond reaching the same trait with the same
arguments is one provider, not a collision.

```freya run
private trait Show:
    public function show(self: Self) returns string
end

private trait Named: Show:
    public function name(self: Self) returns string
    public function describe(self: Self) returns string:
        return self.name() + "=" + self.show()
    end
end

private structure Tag:
    public field text: string
end

implement Show for Tag:
    public function show(self: Tag) returns string:
        return self.text
    end
end

implement Named for Tag:
    public function name(self: Tag) returns string:
        return "tag"
    end
end

private generic function render(value: T) where T: Named returns string:
    return value.describe() + " " + value.show()
end

private function main() returns void:
    print(render<Tag>(new Tag(text: "x")))
end
// output:
// tag=x x
```

## Trait objects: dynamic Trait

`dynamic Show` is a trait object type: a concrete value plus a vtable
of the trait's methods (supertrait methods first, in supertrait
declaration order, then the trait's own). Coercion is implicit
only where a `dynamic` type is expected -- a declaration, assignment,
return, argument, structure field, array or tuple element, ternary
branch, match arm, or enumeration payload -- and the value must implement
the trait; a missing implement is an error naming the type and trait.
A bounded type parameter coerces (`T: Show` to `dynamic Show`), a
`dynamic Named` coerces to `dynamic Show` when `Show` is a supertrait of
`Named`, and any iterable value coerces to `dynamic Iterator<T>`,
including a generator `Iterator<T>`. Containers are invariant:
`Vec[]` does not coerce to `dynamic Show[]`; write the elements where
`dynamic Show` is expected. A `dynamic Iterator<T>` is itself iterable and
takes iterator adapters, and a trait object satisfies its own
trait bound, so `dynamic Iterator<integer>` can instantiate a parameter
bounded `where I: Iterator<integer>`.

Only trait methods are accessible through a `dynamic` value; field access is
an error. A `mutable variable self` method still requires a mutable
variable receiver.

A `dynamic` value is a shared heap object, like an array: copying it aliases
the same concrete value, so a `mutable variable self` call through one
alias is visible through every alias. This is the one place the structure
copy semantics do not apply; it is also what makes cycles through a
`dynamic` value collectable by the ordinary cycle collector.

Object safety: a trait can be used with `dynamic` only when every
method in its supertrait closure mentions `Self` solely as the
receiver. A method taking `Self` as another parameter or
returning `Self` is diagnosed with the method and the reason,
because the concrete type behind a trait object is unknown at the
call site. That excludes `Add`, `Eq`, `Ord`, `Neg`, and the other
operator traits. `dynamic Hash` is excluded because the `hash` method
is not callable. A marker trait with no methods is allowed; its
vtable is empty.

```freya run
private trait Show:
    public function show(self: Self) returns string
end

private structure Tag:
    public field text: string
end

private structure Counter:
    public field n: integer
end

implement Show for Tag:
    public function show(self: Tag) returns string:
        return self.text
    end
end

implement Show for Counter:
    public function show(self: Counter) returns string:
        return "counter"
    end
end

private function main() returns void:
    variable items: dynamic Show[] = [new Tag(text: "a"), new Counter(n: 2)]
    for item: dynamic Show in items:
        print(item.show())
    end
end
// output:
// a
// counter
```

## Builtin traits

The builtin traits are `Add`, `Sub`, `Mul`, `Div`, `Mod`
(`add`/`sub`/`mul`/`div`/`mod(self, other) returns Self`), `Neg` (`neg(self)
returns Self`), `Eq` (`eq(self, other) returns boolean`), `Ord` (`cmp(self, other) returns
integer`, returning negative, zero, or positive), `Iterator<Item>`
(`next(mutable variable self) returns Option<Item>`), and `Hash`, a marker
bound for map keys and set elements whose `hash` method is not callable
and which cannot be implemented. Their names are reserved and cannot be
redeclared.

Implementing them overloads the operators `+ - * / %`, unary `-`,
`==` and `!=` (through `Eq`), `< <= > >=` (through `Ord.cmp`
compared with zero), and the compound assignments
`+= -= *= /= %=` for structure and enumeration receivers, including on a
bounded abstract receiver. `++` and `--` are not overloaded.
Builtin scalar, string, and range semantics keep precedence: trait
operators apply only to structure, enumeration, and abstract receivers, so an
`Eq` implement on a scalar-payload enumeration replaces the builtin enumeration
equality.

Primitive types implement the builtin traits as builtin implement blocks:
`integer` and `float` implement `Add`, `Sub`, `Mul`, `Div`, `Neg`,
`Eq`, and `Ord`, and `integer` also `Mod`; `string` implements `Add`,
`Eq`, and `Ord`; `boolean` and `range` implement `Eq`. So
`total<integer>(2, 3)` satisfies a `where T: Add` bound, and the trait
methods are callable directly: `5.add(2)`, `5.cmp(3)`.

```freya run
private structure Vec:
    public field x: integer
    public field y: integer
end

implement Ord for Vec:
    public function cmp(self: Vec, other: Vec) returns integer:
        if self.x != other.x:
            return self.x < other.x ? -1 : 1
        end
        return self.y < other.y ? -1 : (self.y > other.y ? 1 : 0)
    end
end

private function main() returns void:
    variable a: Vec = new Vec(x: 1, y: 2)
    variable b: Vec = new Vec(x: 3, y: 4)
    print(a < b)
    print(a.cmp(b))
    print(5.add(2))
    print(5.cmp(3))
end
// output:
// true
// -1
// 7
// 1
```

## The iterator protocol

`for x: T in iterable:` accepts an array, a string, a range, a map,
a set, an `Iterator<T>` value, or a user iterator: a structure or enumeration
implementing `Iterator<T>`, or a value of abstract type bounded by
`Iterator<T>`. An inherent `next` method alone does not make a type
iterable. A generic iterator takes its type arguments from the
receiver instantiation; `next` must not declare its own type
parameters.

Adapters are methods on arrays, strings, ranges, maps, sets,
`Iterator<T>`, and user iterators. Map adapters iterate `(K, V)`
entry tuples and set adapters iterate elements, both over a
snapshot taken when the adapter is created. The transforming
adapters are lazy. Their signatures are in
[Core methods](../stdlib/core-methods.md#iterator-adapters).

---

Previous: [Generics](generics.md) | Next: [Classes](classes.md)
