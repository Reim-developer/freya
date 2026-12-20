# Classes

A class is syntax sugar over a struct and its inherent impl. It is
not a second abstraction system and there is no class inheritance:
composition uses fields, and polymorphism uses traits and trait
objects ([Traits](traits.md)). A class value is a struct value. It
copies by value on assignment, argument passing, and return, its
fields are retained and released with the ordinary struct rules,
and cycles through it are collected by the ordinary cycle
collector. The shared, dynamically dispatched form is `dyn Trait`,
whose values alias like arrays.

```freya run
class Counter:
    n: int
    pub name: string
    pub init(name: string):
        self.n = 10
    end
    pub function get(self: Self) -> int:
        return self.n
    end
    pub property doubled: int:
        return self.n * 2
    end
    pub property doubled set(value: int):
        self.n = value / 2
    end
    pub static function starting_at(n: int) -> Self:
        var counter: Counter = Counter::new("seed")
        counter.doubled = n * 2
        return counter
    end
end

function main() -> void:
    var counter: Counter = Counter::new("main")
    print(counter.get())
    counter.doubled = 50
    print(counter.get())
    print(Counter::starting_at(3).get())
    var copy: Counter = counter
    copy.doubled = 2
    print(counter.get())
    print(copy.get())
end
// output:
// 10
// 25
// 3
// 25
// 1
```

## Desugaring

The declaration above desugars to a struct declaration plus one
inherent impl, the class body:

- each field is a struct field carrying member visibility;
- each method is an inherent impl method;
- `init` is a static method named `new`, called `Counter::new(...)`;
- a property getter is an inherent method named for the property,
  and a setter is a `var self` method with an internal name that
  source code cannot spell;
- a static method is an inherent method with no `self`, called
  `Counter::starting_at(...)`.

`class`, `static`, `property`, and `init` are contextual: they are
special only where a class or a class member is expected, so
existing identifiers with those names keep working elsewhere. In a
member signature or field type, `Self` means the class type applied
to its type parameters, as in `Box<T>`. A class may be generic,
with bounds on its type parameters exactly as on a struct; static
calls supply the class arguments, as in `Box<int>::new(7)`, and a
method call on a generic receiver takes the impl parameters from
the receiver type unless the method declares its own.

There are no generator methods, constants, or nested declarations
in a class body. A class implements traits with ordinary
`impl Trait for Counter:` blocks, and a class value coerces to
`dyn Trait` exactly like a struct value.

## Visibility

Class members are private by default; `pub` makes a field, method,
property, static method, or constructor public. Private members
are accessible only from inside the same class body, including its
constructor, static methods, properties, and closures written
there. A trait impl for the class and a separate inherent impl do
not gain private access; they see the public surface only. Struct
fields and struct impl methods keep their existing public default.

Visibility is enforced on field access, function-field calls,
method and property access, static calls, struct literals, and
struct patterns. A class with any private field cannot be built
with a struct literal outside its body; use the constructor. A
class whose fields are all public may still be built with a struct
literal, which bypasses the constructor exactly as it would for a
struct. A pattern may ignore private fields with `..`, but may not
name them outside the class body.

```freya compile-error
class Point:
    x: int
    pub init(x: int)
end

function main() -> void:
    let point: Point = Point::new(1)
    print(point.x)
end
// error: field 'x' of class 'Point' is private
```

## Constructor

`init` declares the one constructor. Its body is optional; with a
body, the body initializes `self` and must not return, because
`self` is returned implicitly. A parameter whose name matches a
field auto-assigns that field before the body runs, and its type
must match the field type. Parameters may have literal defaults
and may be named at the call site, like any function; a variadic
parameter cannot match a field.

A field with no matching parameter takes its zero value: numeric,
bool, and char zero, the empty string, an empty array, map, or set,
the range `0..0`, a tuple or struct of zero values, `None` for an
`Option`, and the first variant of an enum when it is a unit
variant or carries a zero payload. A `dyn`, function, `Iterator`,
`Result`, or bare type-parameter field has no zero value; the
constructor must take a matching parameter for it. That is
diagnosed at the constructor, naming the field.

A class with no `init` has no constructor: `Point::new` is then an
unknown static method, and construction is by struct literal when
every field is public, or by a static factory method. A private
constructor is callable only inside the class body, which is the
factory-only form. Declaring `init` twice, or a static method
named `new` beside it, is a duplicate-method error.

## Static methods and properties

A static method has no `self` and must not declare its own type
parameters; the class parameters are supplied at the call. Calling
a static method on a value, or an instance method through `::`, is
diagnosed with the correct form.

A property getter is read as `value.doubled`, without parentheses.
A setter is written `value.doubled = 50` and desugars to a
`var self` method call, so the receiver must be a mutable
variable, exactly as for a `var self` method; a nested field
receiver is rejected for the same reason. A getter without a
setter is read-only, a setter without a getter is write-only, and
a getter/setter pair must agree on the property type. A property
name collides with a field of the same name. Compound assignment
to a property (`value.doubled += 1`) is not supported; write the
explicit assignment through the getter and setter. There are no
static properties.

---

Previous: [Traits](traits.md) | Next: [Modules](modules.md)
