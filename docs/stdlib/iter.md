# std/iter

Iterator helpers beyond the core adapters, written in Freya. The
core adapters (`map`, `filter`, `take`, `fold`, and the rest) are
in [Core methods](core-methods.md#iterator-adapters).

```text
FROM std IMPORT iter
```

## Generators

These are generator functions returning lazy `Iterator` values.
They compose with `FOR` and every adapter; infinite generators
terminate through `take`.

| Function | Semantics |
| --- | --- |
| `take_while(MUTABLE VALUE VARIABLE source: Iterator OF T, IMMUTABLE VALUE keep: Function(IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE boolean) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE Iterator OF T` | Yields elements while the predicate holds, then stops. |
| `drop_while(MUTABLE VALUE VARIABLE source: Iterator OF T, IMMUTABLE VALUE skip: Function(IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE boolean) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE Iterator OF T` | Skips elements while the predicate holds, then yields the rest. |
| `scan(MUTABLE VALUE VARIABLE source: Iterator OF T, IMMUTABLE VALUE init: A, IMMUTABLE VALUE step: Function(IMMUTABLE VALUE A, IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE A) WHERE T: typing::AnyType, A: typing::AnyType RETURNS IMMUTABLE VALUE Iterator OF A` | Running fold: yields the accumulator after each element. |
| `range_step(IMMUTABLE VALUE start: integer, IMMUTABLE VALUE stop: integer, IMMUTABLE VALUE step: integer) RETURNS IMMUTABLE VALUE Iterator OF integer` | Integers from `start` toward `stop` (exclusive) by `step`, which may be negative. A zero step yields nothing. |
| `repeat(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE Iterator OF T` | The same value forever; consume through `take`. |
| `cycle(IMMUTABLE VALUE xs: ARRAY OF T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE Iterator OF T` | Cycles through a non-empty array forever; an empty array yields nothing. |

An array becomes an `Iterator OF T` through an adapter, for example `(ARRAY 1, 2, 3 END).map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x)`, and a range
likewise.

## Array helpers

| Function | Semantics |
| --- | --- |
| `chunks(IMMUTABLE VALUE xs: ARRAY OF T, IMMUTABLE VALUE size: integer) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE ARRAY OF (ARRAY OF T)` | Consecutive non-overlapping chunks; the last may be short. A non-positive size yields an empty array of chunks. |
| `windows(IMMUTABLE VALUE xs: ARRAY OF T, IMMUTABLE VALUE size: integer) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE ARRAY OF (ARRAY OF T)` | Overlapping windows of the given size, in order. A non-positive size or a size over the array length yields an empty array. |
| `unique(IMMUTABLE VALUE xs: ARRAY OF T) WHERE T: Hash RETURNS IMMUTABLE VALUE ARRAY OF T` | First occurrence of each element, order preserved. |
| `partition(IMMUTABLE VALUE xs: ARRAY OF T, IMMUTABLE VALUE keep: Function(IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE boolean) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE (ARRAY OF T, ARRAY OF T)` | Splits into (matching, not matching), order preserved in both. |

```freya run
FROM std IMPORT iter

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(iter::take_while OF integer(
        (0..100).map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x),
        ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE boolean THEN x LESS THAN 4).sum())
    print(iter::drop_while OF integer(
        ARRAY 1, 2, 3, 1 END.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x),
        ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE boolean THEN x LESS THAN 3).sum())
    print(iter::scan OF integer AND integer(
        ARRAY 1, 2, 3 END.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x), 0,
        ANONYMOUS FUNCTION (IMMUTABLE VALUE acc: integer, IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN acc + x).collect() AT 2)
    print(iter::range_step(0, 10, 3).sum())
    print(iter::range_step(10, 0, -3).sum())
    print(iter::repeat OF integer(7).take(3).sum())
    print(iter::cycle OF integer(ARRAY 1, 2 END).take(5).sum())
    print(len(iter::chunks OF integer(ARRAY 1, 2, 3, 4, 5 END, 2)))
    print(len(iter::windows OF integer(ARRAY 1, 2, 3, 4 END, 3)))
    print(iter::unique OF integer(ARRAY 1, 1, 2, 1, 3 END).sum())

    IMMUTABLE VALUE VARIABLE parts: (ARRAY OF integer, ARRAY OF integer) =
        iter::partition OF integer(ARRAY 1, 2, 3, 4 END, ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE boolean THEN x % 2 EQUAL 0)

    print(parts.0.sum())
    print(parts.1.sum())
END FUNCTION main
```

**Results**

```text
6
4
6
18
22
21
7
3
2
6
6
4
```

---

Previous: [std/result](result.md) | Next: [std/json](json.md)
