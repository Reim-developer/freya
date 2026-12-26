# Functions and closures

## Declaring and calling functions

A function declares parameter types and a return type. A non-void
function must return a value on every path; a `void` function uses
bare `return` or falls off the end. Recursion is ordinary:

```freya run
private function fib(n: int) -> int:
    if n < 2:
        return n
    end
    return fib(n - 1) + fib(n - 2)
end

private function main() -> void:
    print(fib(20))
end
// output:
// 6765
```

Nested calls are limited to 256 live frames; exceeding the limit is
a runtime error with a source location, never a crash.

## Default, named, and variadic parameters

A parameter may declare a literal default. Callers may pass
arguments by name, and the last parameter may be variadic,
collecting the trailing arguments into an array:

```freya run
private function greet(name: string = "world", punct: string = "!") -> string:
    return "hello, " + name + punct
end

private function sum(values: int...) -> int:
    mutable var total: int = 0
    for v: int in values:
        total += v
    end
    return total
end

private function main() -> void:
    print(greet())
    print(greet(punct: "?"))
    print(greet(punct: ".", name: "tuple"))
    print(sum(1, 2, 3, 4))
end
// output:
// hello, world!
// hello, world?
// hello, tuple.
// 10
```

Defaults are literals only, so a default cannot observe caller
state. Named arguments come after positional ones and evaluate in
parameter order. There is no spread syntax; forwarding is explicit.

A `mutable var` parameter is a mutable local copy; a plain
parameter is immutable. Assigning to it never
affects the caller:

```freya run
private function bump(mutable var n: int) -> int:
    n += 1
    return n
end

private function main() -> void:
    var start: int = 41
    print(bump(start))
    print(start)
end
// output:
// 42
// 41
```

## Overloading

Several functions or methods may share one name when every
member of the set carries the `overload` marker. The marker
comes after the visibility and before `async`, `generator`, or
`function`:

```freya run
private trait Show:
    public function show(self: Self) -> string
end

private struct Vec:
    public x: int
end

impl Show for Vec:
    public function show(self: Vec) -> string:
        return "vec"
    end
end

private overload function render(value: int) -> string:
    return "int {value}"
end

private overload function render(value: string) -> string:
    return "string {value}"
end

private overload function describe(value: Vec) -> string:
    return "concrete vec"
end

private overload function describe(value: dyn Show) -> string:
    return "dyn {value.show()}"
end

private function main() -> void:
    print(render(42))
    print(render(value: "freya"))
    var v: Vec = Vec { x: 1 }
    print(describe(v))
    var shown: dyn Show = v
    print(describe(shown))
    var render_int: Function(int) -> string = render
    print(render_int(1))
end
// output:
// int 42
// string freya
// concrete vec
// dyn vec
// int 1
```

A call resolves by the exact argument types; resolution never
converts between numeric types. The one implicit conversion is
coercion to `dyn Trait`, and an exact concrete member beats a
member that needs that coercion, as `describe(v)` shows. When
two members apply only through different coercions, the call
is ambiguous and the error lists the candidates. Named
arguments work and select by the member's parameter names.
Used as a value, the set name needs an expected `Function`
type to select one member; without one it is ambiguous.

Every member declares the marker, one visibility, and one
module: a lone member, a plain function or method sharing the
name, and a set extended from another module are errors. Two
members with the same parameter types are an error even when
their parameter names or return types differ, because the
return type is not part of the signature. Methods overload
within their receiver type, static methods form their own
set, and `self` is not part of a method signature. Generic
members, default and variadic parameters, constructors, trait
methods, and `unsafe extern` functions cannot be overloaded.
The full rules are in
[Declarations](../reference/declarations.md#overloading).

## Function values and anonymous functions

A function type is written `Function(int) -> int`.
`Function` is reserved in type position and names only the
type; an anonymous function value is written with
`anonymous function`. The removed `fn` spelling is
diagnosed with the migration. The expression form uses `=>`; the
block form ends with `end`. Both are expressions and may
appear anywhere a value may: inline, as an argument, as a
return value, in an array, a struct field, or a match arm.

```freya run
private function double(n: int) -> int:
    return n * 2
end

private function apply(f: Function(int) -> int, value: int) -> int:
    return f(value)
end

private function main() -> void:
    var f: Function(int) -> int = double
    print(apply(f, 21))
    print(apply(anonymous function (x: int) -> int => x * x, 6))
    print((anonymous function (x: int) -> int => x + 1)(41))
end
// output:
// 42
// 36
// 42
```

The parameter list may be empty or hold several types, and the
return type may be `void`: `Function() -> int`,
`Function(int, string) -> bool`, and `Function(int) -> void` are
all function types. A function type may also return a function
type, as in `Function() -> Function(int) -> int`, and may appear
wherever a type may: a parameter, a return type, a struct field,
a generic argument such as `Channel<Function(int) -> int>`, or
behind a type alias. Parenthesize it before an array suffix:
`(Function(int) -> int)[]` is an array of functions, while
`Function(int) -> int[]` returns an array. Naming a repeated
function type with an alias keeps signatures short; the alias
and the spelled-out type are the same type:

```freya run
private type IntFn = Function(int) -> int

private function apply(f: IntFn, value: int) -> int:
    return f(value)
end

private function main() -> void:
    var total: int = 40
    var add_total: IntFn =
        anonymous function [capture total] (x: int) -> int => x + total
    var plain: Function(int) -> int = add_total
    print(apply(plain, 2))
end
// output:
// 42
```

A function used as a value takes every argument explicitly:
defaults are not applied through a function value, and a variadic
function value takes the collected array. Anonymous function
parameters therefore have no defaults and are never variadic,
and an anonymous function cannot declare type parameters: its
type `Function(T) -> U` is always concrete. For a generic function
value, declare a named generic function and use it with
explicit type arguments, as in `identity<int>`.

The `async` and `generator` prefixes work the same way:
`async anonymous function (x: int) -> Future<int> => x + 1`
and `generator anonymous function () -> Iterator<int>: ... end`.
A generator must use the block form, because `yield` is a
statement; an async anonymous function may use either form.

## Capture rules

An anonymous function captures only the outer bindings its
capture list names. The list comes before the parameters:
`anonymous function [capture total] (x: int) -> int => x + total`.
With no list, the body may use its parameters, globals,
functions, and constants, but no local binding from the
enclosing scope. Using an undeclared binding, naming a
capture the body never uses, capturing a global, or capturing
the same binding twice is a compile error (E1402) whose help
names the exact list to write.

What a capture means depends on the binding, not on the list.
A `var` binding is captured by value at creation. The
binding itself cannot be reassigned, and the closure holds
its own copy of the value, although a captured array or map
is the same heap value, so mutating its elements is visible
through both. A `mutable var` binding
is captured through a shared cell: assignment inside the
closure is visible outside and in every other closure
capturing the same `mutable var`, and assignment outside is
visible inside.

```freya run
private function make_counter(start: int) -> Function() -> int:
    mutable var count: int = start
    return anonymous function [capture count] () -> int:
        count += 1
        return count
    end
end

private function main() -> void:
    var counter: Function() -> int = make_counter(40)
    print(counter())
    print(counter())
    mutable var base: int = 10
    var read: Function() -> int = anonymous function [capture base] () -> int => base
    base = 20
    print(read())
    var total: int = 100
    var add_total: Function(int) -> int =
        anonymous function [capture total] (x: int) -> int => x + total
    print(add_total(1))
end
// output:
// 41
// 42
// 20
// 101
```

The counter keeps its state between calls because `count` lives in
the shared cell, not in a stack slot. A recursive closure is
written through a `mutable var`, whose cell exists before the closure is
created, and names itself in its own capture list:

```freya run
private function main() -> void:
    mutable var fact: Function(int) -> int = anonymous function [capture fact] (n: int) -> int =>
        n <= 1 ? 1 : n * fact(n - 1)
    print(fact(5))
end
// output:
// 120
```

Nested anonymous functions declare their captures at every
level: an inner function capturing `total` requires the outer
function to capture `total` as well, because the value passes
through the outer environment. Inside a method, `self` is an
ordinary binding and is captured explicitly with
`[capture self]`; there is no implicit receiver capture.

When the list would be long, `[auto capture]` is the explicit
opt-in to capture every free variable the body actually uses.
It never captures globals, functions, or constants, and the
language server shows an inlay hint naming what it captured,
so the list stays visible while reading.

```freya run
private function main() -> void:
    var total: int = 40
    mutable var count: int = 1
    var add: Function(int) -> int =
        anonymous function [auto capture] (x: int) -> int => x + total + count
    count = 2
    print(add(0))
end
// output:
// 42
```

Using an outer binding without declaring it is an error, not
a silent capture:

```freya compile-error
private function main() -> void:
    var total: int = 40
    var add: Function(int) -> int =
        anonymous function (x: int) -> int => x + total
    print(add(2))
end
// error: captures 'total' without declaring it in the capture list
```

Closures escape freely: they can be stored in arrays, struct
fields, and enum payloads, passed, and returned. Their environments
are heap values under the same reference counting and cycle
collection as arrays, so a closure capturing an array that contains
the closure forms a collectable cycle.

---

Previous: [Values and control flow](values-and-control-flow.md) | Next: [Structs, enums, and pattern matching](data-types.md)
