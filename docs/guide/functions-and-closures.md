# Functions and closures

## Declaring and calling functions

A function declares parameter types and a return type. A non-void
function must return a value on every path; a `void` function uses
bare `RETURN` or falls off the end. Recursion is ordinary:

```freya run
PRIVATE FUNCTION fib(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:
	IF n LESS THAN 2:
		RETURN n
	END

	RETURN fib(n - 1) + fib(n - 2)
END FUNCTION fib

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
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
PRIVATE FUNCTION greet(IMMUTABLE VALUE name: string = "world", IMMUTABLE VALUE punct: string =
	"!") RETURNS IMMUTABLE VALUE string:
	RETURN "hello, " + name + punct
END FUNCTION greet

PRIVATE FUNCTION sum(IMMUTABLE VALUE values: integer...) RETURNS IMMUTABLE VALUE integer:
	MUTABLE VALUE VARIABLE total: integer = 0

	FOR IMMUTABLE VALUE v: integer IN values:
		BIND total + v TO total
	END

	RETURN total
END FUNCTION sum

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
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

A `MUTABLE VALUE VARIABLE` parameter is a mutable local copy; a plain
parameter is immutable. Assigning to it never
affects the caller:

```freya run
PRIVATE FUNCTION bump(MUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:
	BIND n + 1 TO n

	RETURN n
END FUNCTION bump

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	IMMUTABLE VALUE VARIABLE start: integer = 41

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
	PUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string
END TRAIT Show

PRIVATE STRUCTURE Vec:
	PUBLIC MUTABLE VALUE FIELD x: integer
END STRUCTURE Vec

IMPLEMENT Show FOR Vec:
	PUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Vec) RETURNS IMMUTABLE VALUE string:
		RETURN "vec"
	END FUNCTION show
END IMPLEMENT Vec

PRIVATE OVERLOAD FUNCTION render(IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE string:
	RETURN "integer {value}"
END FUNCTION render

PRIVATE OVERLOAD FUNCTION render(IMMUTABLE VALUE value: string) RETURNS IMMUTABLE VALUE string:
	RETURN "string {value}"
END FUNCTION render

PRIVATE OVERLOAD FUNCTION describe(IMMUTABLE VALUE value: Vec) RETURNS IMMUTABLE VALUE string:
	RETURN "concrete vec"
END FUNCTION describe

PRIVATE OVERLOAD FUNCTION describe(IMMUTABLE VALUE value: SHARED DYNAMIC Show) RETURNS IMMUTABLE VALUE string:
	RETURN "dynamic {value.show()}"
END FUNCTION describe

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	print(render(42))
	print(render(value: "freya"))

	IMMUTABLE VALUE VARIABLE v: Vec = NEW Vec(x: 1)

	print(describe(v))

	IMMUTABLE VALUE VARIABLE shown: SHARED DYNAMIC Show = v AS SHARED DYNAMIC Show

	print(describe(shown))

	IMMUTABLE VALUE VARIABLE render_integer: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE string =
		render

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
converts between numeric types and never boxes a value into a
trait object. A concrete argument selects the concrete member, as
`describe(v)` shows; the `SHARED DYNAMIC Show` member is reached
only with a trait object, written explicitly as
`v AS SHARED DYNAMIC Show`. A concrete argument matching only
dynamic members matches no member, and the error lists the
candidates. Named
arguments work and select by the member's parameter names.
Used as a value, the set name needs an expected `Function`
type to select one member; without one it is ambiguous.

Members may be generic; a call without type arguments
selects only non-generic members, and a call with type
arguments only generic members of that arity. The full
rules are in
[Declarations](../reference/declarations.md#overloading).

## Function values and anonymous functions

A function type is written `Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer`.
`Function` is reserved in type position and names only the
type; an anonymous function value is written with
`ANONYMOUS FUNCTION`. The expression form uses `THEN`; the
block form ends with `END`. Both are expressions and may
appear anywhere a value may: inline, as an argument, as a
return value, in an array, a structure field, or a match arm.

```freya run
PRIVATE FUNCTION double(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:
	RETURN n * 2
END FUNCTION double

PRIVATE FUNCTION apply(IMMUTABLE VALUE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer,
	IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE integer:
	RETURN f(value)
END FUNCTION apply

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	IMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer =
		double

	print(apply(f, 21))
	print(apply(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x *
		x, 6))
	print((ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x +
		1)(41))
END FUNCTION main
```

**Results**

```text
42
36
42
```

Naming a repeated function type with an alias keeps
signatures short; the alias and the spelled-out type are the
same type. The type rules are in
[Types](../reference/types.md#function-types):

```freya run
PRIVATE TYPE IntegerFunction = Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer

PRIVATE FUNCTION apply(IMMUTABLE VALUE f: IntegerFunction,
	IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE integer:
	RETURN f(value)
END FUNCTION apply

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	IMMUTABLE VALUE VARIABLE total: integer = 40
	IMMUTABLE VALUE VARIABLE add_total: IntegerFunction =
		ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x +
		total
	IMMUTABLE VALUE VARIABLE plain: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer =
		add_total

	print(apply(plain, 2))
END FUNCTION main
```

**Results**

```text
42
```

A function used as a value takes every argument explicitly:
defaults are not applied through a function value, and a
variadic function value takes the collected array. Anonymous
function parameters have no defaults, are never variadic, and
declare no type parameters. For a generic function value,
declare a named generic function and use it with explicit
type arguments, as in `identity OF integer`.

The `ASYNCHRONOUS` and `GENERATOR` prefixes work the same way:
`ASYNCHRONOUS ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE Future OF integer THEN x + 1`
and `GENERATOR ANONYMOUS FUNCTION () RETURNS IMMUTABLE VALUE Iterator OF integer: ... END`.
A generator must use the block form, because `YIELD` is a
statement; an asynchronous anonymous function may use either form.

## Capture rules

An anonymous function captures only the outer bindings its
capture list names. The list comes before the parameters:
`ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x + total`.
With no list, the body may use its parameters, globals,
functions, and constants, but no local binding from the
enclosing scope. Using an undeclared binding, naming a
capture the body never uses, capturing a global, or capturing
the same binding twice is a compile error (E1402) whose help
names the exact list to write.

What a capture means depends on the binding, not on the list.
An `IMMUTABLE VALUE VARIABLE` binding is captured by value at
creation. The binding itself cannot be reassigned, and the
closure holds its own copy of the value; a captured bare
array or map copies on write, so mutating one side is not
visible through the other, and only a `SHARED` container
aliases. A `MUTABLE VALUE VARIABLE` binding
is captured through a shared cell: assignment inside the
closure is visible outside and in every other closure
capturing the same `MUTABLE VALUE VARIABLE`, and assignment outside is
visible inside.

```freya run
PRIVATE FUNCTION make_counter(IMMUTABLE VALUE start: integer) RETURNS IMMUTABLE VALUE Function() RETURNS IMMUTABLE VALUE integer:
	MUTABLE VALUE VARIABLE count: integer = start

	RETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE count () RETURNS IMMUTABLE VALUE integer:
		BIND count + 1 TO count

		RETURN count
	END
END FUNCTION make_counter

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	IMMUTABLE VALUE VARIABLE counter: Function() RETURNS IMMUTABLE VALUE integer = make_counter(40)

	print(counter())
	print(counter())

	MUTABLE VALUE VARIABLE base: integer = 10
	IMMUTABLE VALUE VARIABLE read: Function() RETURNS IMMUTABLE VALUE integer =
		ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE base () RETURNS IMMUTABLE VALUE integer THEN base

	BIND 20 TO base
	print(read())

	IMMUTABLE VALUE VARIABLE total: integer = 100
	IMMUTABLE VALUE VARIABLE add_total: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer =
		ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x +
		total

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
a `MUTABLE VALUE VARIABLE`, whose cell exists before the closure is created,
and names itself in its own capture list:

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	MUTABLE VALUE VARIABLE fact: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer =
		ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE fact (IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer THEN

	CHOOSE 1 WHEN n LESS THAN OR EQUAL 1 OTHERWISE n * fact(n - 1)

	print(fact(5))
END FUNCTION main
```

**Results**

```text
120
```

Nested anonymous functions declare their captures at every
level, and `SELF` inside a method is captured explicitly with
its receiver mode. Every captured binding is named with the
exact mode of its outer binding; the list is the complete
environment of the anonymous function. The rules are in
[Declarations](../reference/declarations.md#capture-rules).

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	IMMUTABLE VALUE VARIABLE total: integer = 40
	MUTABLE VALUE VARIABLE count: integer = 1
	IMMUTABLE VALUE VARIABLE add: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer =
		ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total, MUTABLE VALUE count (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x +
		total + count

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
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	IMMUTABLE VALUE VARIABLE total: integer = 40
	IMMUTABLE VALUE VARIABLE add: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer =
		ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x +
		total

	print(add(2))
END FUNCTION main
```

**Error**

```text
captures 'total' without declaring it in the capture list
```

Closures can be stored in arrays, structure fields, and
enumeration payloads, passed, and returned.

---

Previous: [Values and control flow](values-and-control-flow.md) | Next: [Structures, enumerations, and pattern matching](data-types.md)
