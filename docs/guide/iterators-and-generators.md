# Iterators and generators

## The iterator protocol

A type is iterable when it implements the builtin trait `Iterator<T>`: a
`next` method taking `mutable variable self` and returning `Option<T>`,
where `None` ends iteration. An inherent `next` method alone does not
make a type iterable; the trait implement is the explicit opt-in.

```freya run
private structure Countdown:
    public field current: integer
end

implement Iterator<integer> for Countdown:
    public function next(mutable variable self: Countdown) returns Option<integer>:
        if self.current <= 0:
            return None
        end
        variable value: integer = self.current
        self.current -= 1
        return Some(value)
    end
end

private function main() returns void:
    mutable variable countdown: Countdown = new Countdown(current: 3)
    for n: integer in countdown:
        print(n)
    end
    print(countdown.current)
end
// output:
// 3
// 2
// 1
// 0
```

A named iterator variable advances in place through `mutable variable
self` write-back, so after the loop it holds its final state. Generic
code can bound a parameter by the protocol: `private generic
function drain(mutable variable it: I) where I: Iterator<integer>
returns integer:`.

## Lazy adapters

Adapters are methods on arrays, strings, ranges, maps, sets,
`Iterator<T>` values, and user iterators. The transforming
adapters (`map`, `filter`, `take`, `skip`, `enumerate`, `zip`) are
lazy: they build an `Iterator<T>` and run no user code until a
terminal operation (`collect`, `count`, `sum`, `any`, `all`,
`find`, `for_each`, `fold`) or a `for` loop pulls elements.

```freya run
private function main() returns void:
    variable values: integer[] = [1, 2, 3, 4, 5, 6]
    print(values
        .map(anonymous function (x: integer) returns integer => x * x)
        .filter(anonymous function (x: integer) returns boolean => x % 2 == 0)
        .sum())
    print((0..100).take(4).fold(0, anonymous function (acc: integer, x: integer) returns integer => acc + x))
    for pair: Pair<integer, string> in ["a", "b"].enumerate():
        print(pair.first)
        print(pair.second)
    end
    print(["x", "y"].zip([10, 20]).collect()[1].second)
end
// output:
// 56
// 6
// 0
// a
// 1
// b
// 20
```

An `Iterator<T>` value is a shared cursor. Aliasing it shares the
position: consuming through one alias advances the other, and a
consumed iterator stays consumed. Build a new adapter chain to
iterate again. Laziness is observable: `take` on an infinite
iterator terminates because nothing beyond the taken elements is
ever pulled.

## Generators

A generator is declared explicitly with `generator function` (or a
`generator anonymous function [capture name] (...) returns Iterator<T>:`
block) and suspends at `yield` statements.
Calling one runs no body code; it returns a lazy `Iterator<T>` that
composes with `for` and every adapter.

```freya run
private generator function fibonacci() returns Iterator<integer>:
    mutable variable a: integer = 0
    mutable variable b: integer = 1
    while true:
        yield a
        variable next: integer = a + b
        a = b
        b = next
    end
end

private generator function squares(limit: integer) returns Iterator<integer>:
    for i: integer in 0..limit:
        yield i * i
    end
end

private function main() returns void:
    print(fibonacci().take(7).sum())
    for x: integer in squares(4):
        print(x)
    end
end
// output:
// 20
// 0
// 1
// 4
// 9
```

Bare `return` or falling off the end ends iteration; returning a
value is a type error. Locals, loop state, and match state survive
suspension exactly. Dropping a suspended generator - the last
reference going away, an adapter such as `take` finishing, or
reassignment - runs its deferred cleanups exactly once, in the
same last-registered-first order interleaved with local release
as an ordinary block exit, before the next statement observes
the program. A cleanup failure or `exit` on drop propagates like
a block-exit cleanup failure; the remaining cleanups still run
and the first failure wins. Cycles through generator locals are
collected like any other cycle, and the cleanups run when the
cycle is collected; if a cleanup resurrects the iterator, the
generator is already done and pulling it yields nothing. A
runtime error inside a generator propagates to the pull that
resumed it, with the location inside the generator.

Generators are cooperative: no value is sent back into a
generator, and there is no delegation syntax. For suspension
driven by readiness - timers, channels, file reads - see
[Asynchronous and await](asynchronous.md).
Compose with `for` and adapters instead. The
[std/iter](../stdlib/iter.md) module builds `take_while`, `scan`,
`range_step`, `repeat`, and `cycle` as generators.

---

Previous: [Generics and traits](generics-and-traits.md) | Next: [Asynchronous and await](asynchronous.md)
