# Classes

A class is syntax sugar over a structure and its inherent implement. It is
not a second abstraction system and there is no class inheritance:
composition uses fields, and polymorphism uses traits and trait
objects ([Traits](traits.md)). A class value is a structure value. It
copies by value on assignment, argument passing, and return, its
fields are retained and released with the ordinary structure rules,
and cycles through it are collected by the ordinary cycle
collector. The shared, dynamically dispatched form is `DYNAMIC Trait`,
whose values alias like arrays.

```freya run
PRIVATE CLASS Counter:
    PRIVATE MUTABLE VALUE FIELD n: integer
    PUBLIC MUTABLE VALUE FIELD name: string
    PUBLIC CONSTRUCTOR(IMMUTABLE VALUE name: string):
        BIND 10 TO SELF.n
    END CONSTRUCTOR
    PUBLIC FUNCTION get(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE integer:
        RETURN SELF.n
    END FUNCTION get
    PUBLIC PROPERTY doubled:IMMUTABLE VALUE integer:
        RETURN SELF.n * 2
    END PROPERTY doubled
    PUBLIC PROPERTY doubled SET(IMMUTABLE VALUE value: integer):
        BIND value / 2 TO SELF.n
    END PROPERTY doubled
    PUBLIC STATIC FUNCTION starting_at(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE SELF:
        MUTABLE VALUE VARIABLE counter: Counter = NEW Counter("seed")
        BIND n * 2 TO counter.doubled
        RETURN counter
    END FUNCTION starting_at
END CLASS Counter

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    MUTABLE VALUE VARIABLE counter: Counter = NEW Counter("main")
    print(counter.get())
    BIND 50 TO counter.doubled
    print(counter.get())
    print(Counter::starting_at(3).get())
    MUTABLE VALUE VARIABLE copy: Counter = counter
    BIND 2 TO copy.doubled
    print(counter.get())
    print(copy.get())
END FUNCTION main
```

**Results**

```text
10
25
3
25
1
```

## Desugaring

The declaration above desugars to a structure declaration plus one
inherent implement, the class body:

- each field is a structure field carrying member visibility;
- each method is an inherent implement method;
- `CONSTRUCTOR` declares the constructor, called
  `NEW Counter(...)`; the removed `Counter::new(...)` and
  `init(...)` spellings are diagnosed with a suggestion to
  write the current form;
- - a property getter is an inherent method named for the property, and
  a setter is a `MUTABLE VALUE SELF` method with an internal name
  that source code cannot spell;
- a static method is an inherent method with no `SELF`, called
  `Counter::starting_at(...)`.

`CLASS`, `STATIC`, `PROPERTY`, and `CONSTRUCTOR` are contextual: they are
special only where a class or a class member is expected, so
existing identifiers with those names keep working elsewhere. In a
member signature or field type, `SELF` means the class type applied
to its type parameters, as in `Box OF T`. A class may be generic,
with bounds on its type parameters exactly as on a structure; static
calls supply the class arguments, as in `NEW Box OF integer(7)`, and a
method call on a generic receiver takes the implement parameters from
the receiver type unless the method declares its own.

There are no generator methods, constants, or nested declarations
in a class body. A class implements traits with ordinary
`IMPLEMENT Trait FOR Counter:` blocks, and a class value coerces to
`DYNAMIC Trait` exactly like a structure value.

## Visibility

Every field, method, property, static method, and constructor
declares its visibility explicitly: `PUBLIC` or `PRIVATE`, with
no default. A private class member is accessible only from
inside the same class body, including its constructor, static
methods, properties, and closures written there. A trait implement
for the class and a separate inherent implement do not gain private
access; they see the public surface only. A private constructor
is callable only inside the class body, which is the
factory-only form. The same explicit rule covers structure fields
and inherent implement methods, whose private scope is the declaring
module instead of a class body; see
[Declarations](declarations.md#visibility).

Visibility is enforced on field access, function-field calls,
method and property access, static calls, construction, and
structure patterns. Construction is written only with `NEW`: a
class with a constructor is built through that constructor, and
a class with no constructor is built from its fields, which is
rejected outside the class body when any field is private. A
pattern may ignore private fields with `..`, but may not name
them outside the class body.

```freya compile-error
PRIVATE CLASS Point:
    PRIVATE MUTABLE VALUE FIELD x: integer
    PUBLIC CONSTRUCTOR(IMMUTABLE VALUE x: integer)
END CLASS Point

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE point: Point = NEW Point(1)
    print(point.x)
END FUNCTION main
```

**Error**

```text
field 'x' of class 'Point' is private
```

## Constructor

`PUBLIC CONSTRUCTOR(...)` or `PRIVATE CONSTRUCTOR(...)`
declares the one constructor. Its body is optional; with a
body, the body initializes `SELF` and must not return, because
`SELF` is returned implicitly. A parameter whose name matches a
field auto-assigns that field before the body runs, and its type
must match the field type. Parameters may have literal defaults
and may be named at the call site, like any function; a variadic
parameter cannot match a field.

A field with no matching parameter takes its zero value: numeric,
boolean, and character zero, the empty string, an empty array, map, or set,
the range `0..0`, a tuple or structure of zero values, `None` for an
`Maybe`, and the first variant of an enumeration when it is a unit
variant or carries a zero payload. A `DYNAMIC`, function, `Iterator`,
`Result`, or bare type-parameter field has no zero value; the
constructor must take a matching parameter for it. That is
diagnosed at the constructor, naming the field.

A class with no constructor is constructed from its fields with
`NEW Point(...)`, positional arguments in field declaration order
or named arguments by field name, exactly like a structure. When a
field is private, that construction is rejected outside the class
body and a constructor or a static factory method is the
explicit form. Structures use the same constructor syntax:
`NEW Point(10, 20)` and `NEW Point(y: 20, x: 10)` build the same
value. Generic construction supplies the
class arguments, as in `NEW Box OF integer(7)`. Declaring the
constructor twice, or a static method
named `NEW` beside it, is a duplicate-method error.

## Static methods and properties

A static method has no `SELF` and must not declare its own type
parameters; the class parameters are supplied at the call. Calling
a static method on a value, or an instance method through `::`, is
diagnosed with the correct form.

A property getter is read as `value.doubled`, without parentheses.
A setter is written `BIND 50 TO value.doubled` and desugars to a
`MUTABLE VALUE SELF` method call, so the receiver must be a mutable
variable, exactly as for a `MUTABLE VALUE SELF` method; a nested field
receiver is rejected for the same reason. A getter without a
setter is read-only, a setter without a getter is write-only, and
a getter/setter pair must agree on the property type. A property
name collides with a field of the same name. Compound assignment
to a property (`BIND value.doubled + 1 TO value.doubled`) is not supported; write the
explicit assignment through the getter and setter. There are no
static properties.

---

Previous: [Traits](traits.md) | Next: [Modules](modules.md)
