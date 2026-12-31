# Classes

A class is syntax sugar over a structure and its inherent implement. It is
not a second abstraction system and there is no class inheritance:
composition uses fields, and polymorphism uses traits and trait
objects ([Traits](traits.md)). A class value is a structure value. It
copies by value on assignment, argument passing, and return, its
fields are retained and released with the ordinary structure rules,
and cycles through it are collected by the ordinary cycle
collector. The shared, dynamically dispatched form is `SHARED DYNAMIC Trait`,
whose values alias like arrays.

```freya run
PRIVATE CLASS Counter:
    PRIVATE MUTABLE VALUE FIELD n: integer = 10
    PUBLIC MUTABLE VALUE FIELD name: string

    PUBLIC CONSTRUCTOR(IMMUTABLE VALUE name: string):
        BIND name TO SELF.name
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
`IMPLEMENT Trait FOR Counter:` blocks, and a class value converts
to `SHARED DYNAMIC Trait` with `AS` exactly like a structure
value.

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

    PUBLIC CONSTRUCTOR(IMMUTABLE VALUE x: integer):
        BIND x TO SELF.x
      END CONSTRUCTOR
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
declares the one constructor. Its body is optional only when
every field declares an initializer; with a body, the body
initializes `SELF` and must not return, because `SELF` is
returned implicitly. Parameters may have literal defaults and
may be named at the call site, like any function.

A field may declare an initializer after its type:

```freya run
PRIVATE CLASS Counter:
    PUBLIC MUTABLE VALUE FIELD count: integer = 0
    PUBLIC IMMUTABLE VALUE FIELD name: string

    PUBLIC CONSTRUCTOR(IMMUTABLE VALUE name: string):
        BIND name TO SELF.name
      END CONSTRUCTOR
END CLASS Counter

PRIVATE STRUCTURE Point:
    PUBLIC MUTABLE VALUE FIELD x: integer = 0
    PUBLIC MUTABLE VALUE FIELD y: integer = 0
END STRUCTURE Point

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE counter: Counter = NEW Counter("main")
    print(counter.count)
    IMMUTABLE VALUE VARIABLE point: Point = NEW Point(y: 20)
    print(point.x)
    print(point.y)
END FUNCTION main
```

**Results**

```text
0
0
20
```

The initializer is an ordinary expression of the field type,
checked in the declaring module and type-parameter scope. It
may reference constants, functions, and imports of that module.
`SELF`, constructor parameters, and other fields are not in
scope in an initializer. The initializer is evaluated fresh
for every construction, in field declaration order, before the
constructor body runs, so a collection initializer builds a new
collection for every value. A reference field initializer
follows the reference field construction rules: a place is
aliased, and any other value is wrapped in a fresh cell for
every construction.

A constructor parameter whose name matches a field assigns
nothing by itself. Every field without an initializer must be
assigned by a direct `BIND ... TO SELF.field` on every path
that falls through to the end of the constructor body; a field
assigned only inside a conditional or loop that may not run is
not initialized, and assignment through a property, an alias, a
nested field, or a method call does not initialize a field.
Reading `SELF` before every field is initialized, or reading
`SELF.field` before that field is initialized on every path to
the read, is a compile error naming the class and the fields
that are not yet initialized. A missing initialization is a
compile error naming the class and the fields; there is no
zero value for an omitted field.

An immutable field is initialized once. A field initializer is
that initialization, so the constructor body cannot assign an
immutable field that declares one. An immutable field without
an initializer is assigned by one direct `BIND` in the
constructor; a second assignment, including one on a path where
the field may already be initialized, and an assignment inside
a loop, are compile errors. A mutable field with an
initializer may be reassigned in the constructor body as an
ordinary assignment.

A class with no constructor is constructed from its fields with
`NEW Point(...)`, positional arguments in field declaration order
or named arguments by field name, exactly like a structure. A
field with an initializer may be omitted only when every
supplied argument is named; positional construction supplies
every field, so a positional argument never shifts into a later
field. When a field is private, that construction is rejected
outside the class body and a constructor or a static factory
method is the explicit form. Structures use the same
construction syntax: `NEW Point(10, 20)` and
`NEW Point(y: 20, x: 10)` build the same value, and supplied
arguments evaluate in the order written, followed by the
initializers of omitted fields in declaration order. Generic
construction supplies the class arguments, as in
`NEW Box OF integer(7)`. Declaring the constructor twice, or a
static method named `NEW` beside it, is a duplicate-method
error.

## Static methods and properties

A static method has no `SELF` and must not declare its own type
parameters; the class parameters are supplied at the call. Calling
a static method on a value, or an instance method through `::`, is
diagnosed with the correct form.

A property getter is read as `value.doubled`, without parentheses.
A setter is written `BIND 50 TO value.doubled` and desugars to a
`MUTABLE VALUE SELF` method call, so the receiver must be a mutable
place, exactly as for a `MUTABLE VALUE SELF` method; a nested
mutable field receiver such as `BIND 50 TO holder.value.doubled`
writes back through the field. A getter without a
setter is read-only, a setter without a getter is write-only, and
a getter/setter pair must agree on the property type. A property
name collides with a field of the same name. Compound assignment
to a property (`BIND value.doubled + 1 TO value.doubled`) is not supported; write the
explicit assignment through the getter and setter. There are no
static properties.

---

Previous: [Traits](traits.md) | Next: [Modules](modules.md)
