# std/iter

Iterator helpers beyond the core adapters, written in Freya. The
core adapters (`map`, `filter`, `take`, `fold`, and the rest) are
in [Core methods](core-methods.md#iterator-adapters).

```text
IMPORT std::iter FROM std AS iter
```

## Generators

These are generator functions returning lazy `Iterator` values.
They compose with `FOR` and every adapter; infinite generators
terminate through `take`.

| Function | Semantics |
| --- | --- |
| `take_while(MUTABLE VARIABLE source: Iterator OF T, keep: Function(T) RETURNS boolean) WHERE T: typing::AnyType RETURNS Iterator OF T` | Yields elements while the predicate holds, then stops. |
| `drop_while(MUTABLE VARIABLE source: Iterator OF T, skip: Function(T) RETURNS boolean) WHERE T: typing::AnyType RETURNS Iterator OF T` | Skips elements while the predicate holds, then yields the rest. |
| `scan(MUTABLE VARIABLE source: Iterator OF T, init: A, step: Function(A, T) RETURNS A) WHERE T: typing::AnyType, A: typing::AnyType RETURNS Iterator OF A` | Running fold: yields the accumulator after each element. |
| `range_step(start: integer, stop: integer, step: integer) RETURNS Iterator OF integer` | Integers from `start` toward `stop` (exclusive) by `step`, which may be negative. A zero step yields nothing. |
| `repeat(value: T) WHERE T: typing::AnyType RETURNS Iterator OF T` | The same value forever; consume through `take`. |
| `cycle(xs: ARRAY OF T) WHERE T: typing::AnyType RETURNS Iterator OF T` | Cycles through a non-empty array forever; an empty array yields nothing. |

An array becomes an `Iterator OF T` through an adapter, for example `(ARRAY 1, 2, 3 END).map(ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x)`, and a range
likewise.

## Array helpers

| Function | Semantics |
| --- | --- |
| `chunks(xs: ARRAY OF T, size: integer) WHERE T: typing::AnyType RETURNS ARRAY OF (ARRAY OF T)` | Consecutive non-overlapping chunks; the last may be short. A non-positive size yields an empty array of chunks. |
| `windows(xs: ARRAY OF T, size: integer) WHERE T: typing::AnyType RETURNS ARRAY OF (ARRAY OF T)` | Overlapping windows of the given size, in order. A non-positive size or a size over the array length yields an empty array. |
| `unique(xs: ARRAY OF T) WHERE T: Hash RETURNS ARRAY OF T` | First occurrence of each element, order preserved. |
| `partition(xs: ARRAY OF T, keep: Function(T) RETURNS boolean) WHERE T: typing::AnyType RETURNS (ARRAY OF T, ARRAY OF T)` | Splits into (matching, not matching), order preserved in both. |

```freya run
IMPORT std::iter FROM std AS iter

PRIVATE FUNCTION main() RETURNS void:
    print(iter::take_while OF integer(
        (0..100).map(ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x),
        ANONYMOUS FUNCTION (x: integer) RETURNS boolean THEN x LESS THAN 4).sum())
    print(iter::drop_while OF integer(
        ARRAY 1, 2, 3, 1 END.map(ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x),
        ANONYMOUS FUNCTION (x: integer) RETURNS boolean THEN x LESS THAN 3).sum())
    print(iter::scan OF integer AND integer(
        ARRAY 1, 2, 3 END.map(ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x), 0,
        ANONYMOUS FUNCTION (acc: integer, x: integer) RETURNS integer THEN acc + x).collect() AT 2)
    print(iter::range_step(0, 10, 3).sum())
    print(iter::range_step(10, 0, -3).sum())
    print(iter::repeat OF integer(7).take(3).sum())
    print(iter::cycle OF integer(ARRAY 1, 2 END).take(5).sum())
    print(len(iter::chunks OF integer(ARRAY 1, 2, 3, 4, 5 END, 2)))
    print(len(iter::windows OF integer(ARRAY 1, 2, 3, 4 END, 3)))
    print(iter::unique OF integer(ARRAY 1, 1, 2, 1, 3 END).sum())
    VARIABLE parts: (ARRAY OF integer, ARRAY OF integer) =
        iter::partition OF integer(ARRAY 1, 2, 3, 4 END, ANONYMOUS FUNCTION (x: integer) RETURNS boolean THEN x % 2 EQUAL 0)
    print(parts.0.sum())
    print(parts.1.sum())
END FUNCTION main
// output:
// 6
// 4
// 6
// 18
// 22
// 21
// 7
// 3
// 2
// 6
// 6
// 4
```

---

Previous: [std/result](result.md) | Next: [std/json](json.md)
