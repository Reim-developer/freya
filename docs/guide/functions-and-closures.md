# Functions and closures

## Declaring and calling functions

A function declares parameter types and a return type. A non-void
function must return a value on every path; a `void` function uses
bare `return` or falls off the end. Recursion is ordinary:

```freya run
function fib(n: int) -> int:
    if n < 2:
        return n
    end
    return fib(n - 1) + fib(n - 2)
end

function main() -> void:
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
function greet(name: string = "world", punct: string = "!") -> string:
    return "hello, " + name + punct
end

function sum(values: int...) -> int:
    mutable var total: int = 0
    for v: int in values:
        total += v
    end
    return total
end

function main() -> void:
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
function bump(mutable var n: int) -> int:
    n += 1
    return n
end

function main() -> void:
    var start: int = 41
    print(bump(start))
    print(start)
end
// output:
// 42
// 41
```

## Function values and lambdas

A function type is written `fn(int) -> int`. A named function is a
value of its function type, and a lambda is written with `fn`.
The short form is `fn(x: int) -> int => x + 1`; the block form ends
with `end`.

```freya run
function double(n: int) -> int:
    return n * 2
end

function apply(f: fn(int) -> int, value: int) -> int:
    return f(value)
end

function main() -> void:
    var f: fn(int) -> int = double
    print(apply(f, 21))
    print(apply(fn(x: int) -> int => x * x, 6))
end
// output:
// 42
// 36
```

A function used as a value takes every argument explicitly:
defaults are not applied through a function value, and a variadic
function value takes the collected array. Lambda parameters
therefore have no defaults and are never variadic.

## Capture rules

Closures capture immutable bindings by value, at creation. A
`mutable var`
binding is captured through a shared cell: assignment inside the
closure is visible outside and in every other closure capturing
the same `mutable var`, and assignment outside is visible inside.

```freya run
function make_counter(start: int) -> fn() -> int:
    mutable var count: int = start
    return fn() -> int:
        count += 1
        return count
    end
end

function main() -> void:
    var counter: fn() -> int = make_counter(40)
    print(counter())
    print(counter())
    mutable var base: int = 10
    var read: fn() -> int = fn() -> int => base
    base = 20
    print(read())
end
// output:
// 41
// 42
// 20
```

The counter keeps its state between calls because `count` lives in
the shared cell, not in a stack slot. A recursive closure is
written through a `mutable var`, whose cell exists before the closure is
created:

```freya run
function main() -> void:
    mutable var fact: fn(int) -> int = fn(n: int) -> int =>
        n <= 1 ? 1 : n * fact(n - 1)
    print(fact(5))
end
// output:
// 120
```

Closures escape freely: they can be stored in arrays, struct
fields, and enum payloads, passed, and returned. Their environments
are heap values under the same reference counting and cycle
collection as arrays, so a closure capturing an array that contains
the closure forms a collectable cycle.

---

Previous: [Values and control flow](values-and-control-flow.md) | Next: [Concise mode](concise-mode.md)
