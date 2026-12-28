# Functions and closures

## Declaring and calling functions

A function declares parameter types and a return type. A non-void
function must return a value on every path; a `void` function uses
bare `RETURN` or falls off the end. Recursion is ordinary:

```freya run
PRIVATE FUNCTION fib(n: integer) RETURNS integer:
    IF n LESS THAN 2:
        RETURN n
    END
    RETURN fib(n - 1) + fib(n - 2)
END FUNCTION fib

PRIVATE FUNCTION main() RETURNS void:
    print(fib(20))
END FUNCTION main
```

**Results**

```text
6765
```

Nested calls are limited to 256 live frames; exceeding the limit is
a runtime error with a source location, never a crash.

## Default, named, and variadic parameters

A parameter may declare a literal default. Callers may pass
arguments by name, and the last parameter may be variadic,
collecting the trailing arguments into an array:

```freya run
PRIVATE FUNCTION greet(name: string = "world", punct: string = "!") RETURNS string:
    RETURN "hello, " + name + punct
END FUNCTION greet

PRIVATE FUNCTION sum(values: integer...) RETURNS integer:
    MUTABLE VARIABLE total: integer = 0
    FOR v: integer IN values:
        BIND total + v TO total
    END
    RETURN total
END FUNCTION sum

PRIVATE FUNCTION main() RETURNS void:
    print(greet())
    print(greet(punct: "?"))
    print(greet(punct: ".", name: "tuple"))
    print(sum(1, 2, 3, 4))
END FUNCTION main
```

**Results**

```text
hello, world!
hello, world?
hello, tuple.
10
```

Defaults are literals only, so a default cannot observe caller
state. Named arguments come after positional ones and evaluate in
parameter order. There is no spread syntax; forwarding is explicit.

A `MUTABLE VARIABLE` parameter is a mutable local copy; a plain
parameter is immutable. Assigning to it never
affects the caller:

```freya run
PRIVATE FUNCTION bump(MUTABLE VARIABLE n: integer) RETURNS integer:
    BIND n + 1 TO n
    RETURN n
END FUNCTION bump

PRIVATE FUNCTION main() RETURNS void:
    VARIABLE start: integer = 41
    print(bump(start))
    print(start)
END FUNCTION main
```

**Results**

```text
42
41
```

## Overloading

Several functions or methods may share one name when every
member of the set carries the `OVERLOAD` marker. The marker
comes after the visibility and before `ASYNCHRONOUS`, `GENERATOR`, or
`FUNCTION`:

```freya run
PRIVATE TRAIT Show:
    PUBLIC FUNCTION show(SELF: SELF) RETURNS string
END TRAIT Show

PRIVATE STRUCTURE Vec:
    PUBLIC FIELD x: integer
END STRUCTURE Vec

IMPLEMENT Show FOR Vec:
    PUBLIC FUNCTION show(SELF: Vec) RETURNS string:
        RETURN "vec"
    END FUNCTION show
END IMPLEMENT Vec

PRIVATE OVERLOAD FUNCTION render(value: integer) RETURNS string:
    RETURN "integer {value}"
END FUNCTION render

PRIVATE OVERLOAD FUNCTION render(value: string) RETURNS string:
    RETURN "string {value}"
END FUNCTION render

PRIVATE OVERLOAD FUNCTION describe(value: Vec) RETURNS string:
    RETURN "concrete vec"
END FUNCTION describe

PRIVATE OVERLOAD FUNCTION describe(value: DYNAMIC Show) RETURNS string:
    RETURN "dynamic {value.show()}"
END FUNCTION describe

PRIVATE FUNCTION main() RETURNS void:
    print(render(42))
    print(render(value: "freya"))
    VARIABLE v: Vec = NEW Vec(x: 1)
    print(describe(v))
    VARIABLE shown: DYNAMIC Show = v
    print(describe(shown))
    VARIABLE render_integer: Function(integer) RETURNS string = render
    print(render_integer(1))
END FUNCTION main
```

**Results**

```text
integer 42
string freya
concrete vec
dynamic vec
integer 1
```

A call resolves by the exact argument types; resolution never
converts between numeric types. The one implicit conversion is
coercion to `DYNAMIC Trait`, and an exact concrete member beats a
member that needs that coercion, as `describe(v)` shows. When
two members apply only through different coercions, the call
is ambiguous and the error lists the candidates. Named
arguments work and select by the member's parameter names.
Used as a value, the set name needs an expected `Function`
type to select one member; without one it is ambiguous.

Members may be generic. A call without type arguments
selects only non-generic members, and a call with type
arguments only generic members of that arity, matched by
their substituted parameter types: with a plain
`render(value: integer)` member and a generic
`render(value: T)` member, `render(1)` selects the plain
member and `render OF integer(1)` the generic one. The same
selection applies to a member used as a value, as in
`render OF string`. Method sets on a generic receiver match
the concrete receiver and take combined implement-first type
arguments.

Every member declares the marker, one visibility, and one
module: a lone member, a plain function or method sharing the
name, and a set extended from another module are errors. Two
members with the same parameter types are an error even when
their parameter names or return types differ, because the
return type is not part of the signature. Methods overload
within their receiver type, static methods form their own
set, and `SELF` is not part of a method signature. Default
and variadic parameters, constructors, trait methods, and
`UNSAFE FOREIGN` functions cannot be overloaded.
The full rules are in
[Declarations](../reference/declarations.md#overloading).

## Function values and anonymous functions

A function type is written `Function(integer) RETURNS integer`.
`Function` is reserved in type position and names only the
type; an anonymous function value is written with
`ANONYMOUS FUNCTION`. The expression form uses `THEN`; the
block form ends with `END`. Both are expressions and may
appear anywhere a value may: inline, as an argument, as a
return value, in an array, a structure field, or a match arm.

```freya run
PRIVATE FUNCTION double(n: integer) RETURNS integer:
    RETURN n * 2
END FUNCTION double

PRIVATE FUNCTION apply(f: Function(integer) RETURNS integer, value: integer) RETURNS integer:
    RETURN f(value)
END FUNCTION apply

PRIVATE FUNCTION main() RETURNS void:
    VARIABLE f: Function(integer) RETURNS integer = double
    print(apply(f, 21))
    print(apply(ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x * x, 6))
    print((ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x + 1)(41))
END FUNCTION main
```

**Results**

```text
42
36
42
```

The parameter list may be empty or hold several types, and the
return type may be `void`: `Function() RETURNS integer`,
`Function(integer, string) RETURNS boolean`, and `Function(integer) RETURNS void` are
all function types. A function type may also return a function
type, as in `Function() RETURNS Function(integer) RETURNS integer`, and may appear
wherever a type may: a parameter, a return type, a structure field,
a generic argument such as `Channel OF Function(integer) RETURNS integer`, or
behind a type alias. Parenthesize it before an array suffix:
`ARRAY OF (Function(integer) RETURNS integer)` is an array of functions, while
`Function(integer) RETURNS ARRAY OF integer` returns an array. Naming a repeated
function type with an alias keeps signatures short; the alias
and the spelled-out type are the same type:

```freya run
PRIVATE TYPE IntegerFunction = Function(integer) RETURNS integer

PRIVATE FUNCTION apply(f: IntegerFunction, value: integer) RETURNS integer:
    RETURN f(value)
END FUNCTION apply

PRIVATE FUNCTION main() RETURNS void:
    VARIABLE total: integer = 40
    VARIABLE add_total: IntegerFunction =
        ANONYMOUS FUNCTION CAPTURE total (x: integer) RETURNS integer THEN x + total
    VARIABLE plain: Function(integer) RETURNS integer = add_total
    print(apply(plain, 2))
END FUNCTION main
```

**Results**

```text
42
```

A function used as a value takes every argument explicitly:
defaults are not applied through a function value, and a variadic
function value takes the collected array. Anonymous function
parameters therefore have no defaults and are never variadic,
and an anonymous function cannot declare type parameters: its
type `Function(T) RETURNS U` is always concrete. For a generic function
value, declare a named generic function and use it with
explicit type arguments, as in `identity OF integer`.

The `ASYNCHRONOUS` and `GENERATOR` prefixes work the same way:
`ASYNCHRONOUS ANONYMOUS FUNCTION (x: integer) RETURNS Future OF integer THEN x + 1`
and `GENERATOR ANONYMOUS FUNCTION () RETURNS Iterator OF integer: ... END`.
A generator must use the block form, because `YIELD` is a
statement; an asynchronous anonymous function may use either form.

## Capture rules

An anonymous function captures only the outer bindings its
capture list names. The list comes before the parameters:
`ANONYMOUS FUNCTION CAPTURE total (x: integer) RETURNS integer THEN x + total`.
With no list, the body may use its parameters, globals,
functions, and constants, but no local binding from the
enclosing scope. Using an undeclared binding, naming a
capture the body never uses, capturing a global, or capturing
the same binding twice is a compile error (E1402) whose help
names the exact list to write.

What a capture means depends on the binding, not on the list.
A `VARIABLE` binding is captured by value at creation. The
binding itself cannot be reassigned, and the closure holds
its own copy of the value, although a captured array or map
is the same heap value, so mutating its elements is visible
through both. A `MUTABLE VARIABLE` binding
is captured through a shared cell: assignment inside the
closure is visible outside and in every other closure
capturing the same `MUTABLE VARIABLE`, and assignment outside is
visible inside.

```freya run
PRIVATE FUNCTION make_counter(start: integer) RETURNS Function() RETURNS integer:
    MUTABLE VARIABLE count: integer = start
    RETURN ANONYMOUS FUNCTION CAPTURE count () RETURNS integer:
        BIND count + 1 TO count
        RETURN count
    END
END FUNCTION make_counter

PRIVATE FUNCTION main() RETURNS void:
    VARIABLE counter: Function() RETURNS integer = make_counter(40)
    print(counter())
    print(counter())
    MUTABLE VARIABLE base: integer = 10
    VARIABLE read: Function() RETURNS integer = ANONYMOUS FUNCTION CAPTURE base () RETURNS integer THEN base
    BIND 20 TO base
    print(read())
    VARIABLE total: integer = 100
    VARIABLE add_total: Function(integer) RETURNS integer =
        ANONYMOUS FUNCTION CAPTURE total (x: integer) RETURNS integer THEN x + total
    print(add_total(1))
END FUNCTION main
```

**Results**

```text
41
42
20
101
```

The counter keeps its state between calls because `count` lives in the
shared cell, not in a stack slot. A recursive closure is written through
a `MUTABLE VARIABLE`, whose cell exists before the closure is created,
and names itself in its own capture list:

```freya run
PRIVATE FUNCTION main() RETURNS void:
    MUTABLE VARIABLE fact: Function(integer) RETURNS integer = ANONYMOUS FUNCTION CAPTURE fact (n: integer) RETURNS integer THEN
        CHOOSE 1 WHEN n LESS THAN OR EQUAL 1 OTHERWISE n * fact(n - 1)
    print(fact(5))
END FUNCTION main
```

**Results**

```text
120
```

Nested anonymous functions declare their captures at every
level: an inner function capturing `total` requires the outer
function to capture `total` as well, because the value passes
through the outer environment. Inside a method, `SELF` is an
ordinary binding and is captured explicitly with
`CAPTURE SELF`; there is no implicit receiver capture.

When the list would be long, `AUTO CAPTURE` is the explicit
opt-in to capture every free variable the body actually uses.
It never captures globals, functions, or constants, and the
language server shows an inlay hint naming what it captured,
so the list stays visible while reading.

```freya run
PRIVATE FUNCTION main() RETURNS void:
    VARIABLE total: integer = 40
    MUTABLE VARIABLE count: integer = 1
    VARIABLE add: Function(integer) RETURNS integer =
        ANONYMOUS FUNCTION AUTO CAPTURE (x: integer) RETURNS integer THEN x + total + count
    BIND 2 TO count
    print(add(0))
END FUNCTION main
```

**Results**

```text
42
```

Using an outer binding without declaring it is an error, not
a silent capture:

```freya compile-error
PRIVATE FUNCTION main() RETURNS void:
    VARIABLE total: integer = 40
    VARIABLE add: Function(integer) RETURNS integer =
        ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x + total
    print(add(2))
END FUNCTION main
```

**Error**

```text
captures 'total' without declaring it in the capture list
```

Closures escape freely: they can be stored in arrays, structure
fields, and enumeration payloads, passed, and returned. Their environments
are heap values under the same reference counting and cycle
collection as arrays, so a closure capturing an array that contains
the closure forms a collectable cycle.

---

Previous: [Values and control flow](values-and-control-flow.md) | Next: [Structures, enumerations, and pattern matching](data-types.md)
