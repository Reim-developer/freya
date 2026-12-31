# Iterators and generators

## The iterator protocol

A type is iterable when it implements the builtin trait `Iterator OF T`: a
`next` method taking `MUTABLE VALUE SELF` and returning `Maybe OF T`,
where `None` ends iteration. An inherent `next` method alone does not
make a type iterable; the trait implement is the explicit opt-in.

```freya run
PRIVATE STRUCTURE Countdown:
    PUBLIC MUTABLE VALUE FIELD current: integer
END STRUCTURE Countdown

IMPLEMENT Iterator OF integer FOR Countdown:
    PUBLIC FUNCTION next(MUTABLE VALUE SELF: Countdown) RETURNS IMMUTABLE VALUE Maybe OF integer:
        IF SELF.current LESS THAN OR EQUAL 0:
            RETURN None
        END

        IMMUTABLE VALUE VARIABLE value: integer = SELF.current

        BIND SELF.current - 1 TO SELF.current

        RETURN Some(value)
    END FUNCTION next
END IMPLEMENT Countdown

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    MUTABLE VALUE VARIABLE countdown: Countdown = NEW Countdown(current: 3)

    FOR IMMUTABLE VALUE n: integer IN countdown:
        print(n)
    END

    print(countdown.current)
END FUNCTION main
```

**Results**

```text
3
2
1
0
```

A named iterator variable advances in place through `MUTABLE VALUE
SELF` write-back, so after the loop it holds its final state. So
does an iterator stored in a mutable place, such as
`holder.counter`, `counters AT 0`, or `by_name AT "main"`: each
advance writes back into the place before the body runs, so
breaking out and looping over the place again resumes where the
first loop stopped, and a bare alias of the holder does not
observe the advance. The place must be mutable, exactly as for a
mutable-self method receiver. A
container may implement `Iterator OF Item` for its bare form, its
`SHARED` form, or both; `FOR` over that form then calls the
implement `next` and binds `Item` values, and adapters such as
`map` and `filter` dispatch the same implement, while a form
with no implement keeps builtin element iteration. Generic
code can bound a parameter by the protocol: `PRIVATE GENERIC
FUNCTION drain(MUTABLE VALUE it: I) WHERE I: Iterator OF integer
RETURNS IMMUTABLE VALUE integer:`.

## Lazy adapters

Adapters are methods on arrays, strings, ranges, maps, sets,
`Iterator OF T` values, and user iterators. The transforming
adapters (`map`, `filter`, `take`, `skip`, `enumerate`, `zip`) are
lazy: they build an `Iterator OF T` and run no user code until a
terminal operation (`collect`, `count`, `sum`, `any`, `all`,
`find`, `for_each`, `fold`) or a `FOR` loop pulls elements.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE values: ARRAY OF integer = ARRAY 1, 2, 3, 4, 5, 6 END

    print(values
        .map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x * x)
        .filter(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE boolean THEN x % 2 EQUAL 0)
        .sum())
    print((0..100).take(4).fold(0, ANONYMOUS FUNCTION (IMMUTABLE VALUE acc: integer, IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN acc + x))

    FOR IMMUTABLE VALUE pair: Pair OF integer AND string IN ARRAY "a", "b" END.enumerate():
        print(pair.first)
        print(pair.second)
    END

    print(ARRAY "x", "y" END.zip(ARRAY 10, 20 END).collect() AT 1.second)
END FUNCTION main
```

**Results**

```text
56
6
0
a
1
b
20
```

An `Iterator OF T` value is a shared cursor. Aliasing it shares the
position: consuming through one alias advances the other, and a
consumed iterator stays consumed. Build a new adapter chain to
iterate again. Laziness is observable: `take` on an infinite
iterator terminates because nothing beyond the taken elements is
ever pulled.

## Generators

A generator is declared explicitly with `GENERATOR FUNCTION` (or a
`GENERATOR ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE name (...) RETURNS IMMUTABLE VALUE Iterator OF T:`
block) and suspends at `YIELD` statements.
Calling one runs no body code; it returns a lazy `Iterator OF T` that
composes with `FOR` and every adapter.

```freya run
PRIVATE GENERATOR FUNCTION fibonacci() RETURNS IMMUTABLE VALUE Iterator OF integer:
    MUTABLE VALUE VARIABLE a: integer = 0
    MUTABLE VALUE VARIABLE b: integer = 1

    WHILE TRUE:
        YIELD a

        IMMUTABLE VALUE VARIABLE next: integer = a + b

        BIND b TO a
        BIND next TO b
    END
END FUNCTION fibonacci

PRIVATE GENERATOR FUNCTION squares(IMMUTABLE VALUE limit: integer) RETURNS IMMUTABLE VALUE Iterator OF integer:
    FOR IMMUTABLE VALUE i: integer IN 0..limit:
        YIELD i * i
    END
END FUNCTION squares

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(fibonacci().take(7).sum())

    FOR IMMUTABLE VALUE x: integer IN squares(4):
        print(x)
    END
END FUNCTION main
```

**Results**

```text
20
0
1
4
9
```

Bare `RETURN` or falling off the end ends iteration; returning a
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
Compose with `FOR` and adapters instead. The
[std/iter](../stdlib/iter.md) module builds `take_while`, `scan`,
`range_step`, `repeat`, and `cycle` as generators.

---

Previous: [Generics and traits](generics-and-traits.md) | Next: [Asynchronous and await](asynchronous.md)
