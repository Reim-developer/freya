# std/iter

Iterator helpers beyond the core adapters, written in Freya. The
core adapters (`map`, `filter`, `take`, `fold`, and the rest) are
in [Core methods](core-methods.md#iterator-adapters).

```text
import std::iter from std as iter
```

## Generators

These are generator functions returning lazy `Iterator` values.
They compose with `for` and every adapter; infinite generators
terminate through `take`.

| Function | Semantics |
| --- | --- |
| `take_while<T>(mutable variable source: Iterator<T>, keep: Function(T) returns boolean) returns Iterator<T>` | Yields elements while the predicate holds, then stops. |
| `drop_while<T>(mutable variable source: Iterator<T>, skip: Function(T) returns boolean) returns Iterator<T>` | Skips elements while the predicate holds, then yields the rest. |
| `scan<T, A>(mutable variable source: Iterator<T>, init: A, step: Function(A, T) returns A) returns Iterator<A>` | Running fold: yields the accumulator after each element. |
| `range_step(start: integer, stop: integer, step: integer) returns Iterator<integer>` | Integers from `start` toward `stop` (exclusive) by `step`, which may be negative. A zero step yields nothing. |
| `repeat<T>(value: T) returns Iterator<T>` | The same value forever; consume through `take`. |
| `cycle<T>(xs: T[]) returns Iterator<T>` | Cycles through a non-empty array forever; an empty array yields nothing. |

An array becomes an `Iterator<T>` through an adapter, for example `[1,
2, 3].map(anonymous function (x: integer) returns integer => x)`, and a range
likewise.

## Array helpers

| Function | Semantics |
| --- | --- |
| `chunks<T>(xs: T[], size: integer) returns T[][]` | Consecutive non-overlapping chunks; the last may be short. A non-positive size yields an empty array of chunks. |
| `windows<T>(xs: T[], size: integer) returns T[][]` | Overlapping windows of the given size, in order. A non-positive size or a size over the array length yields an empty array. |
| `unique<T: Hash>(xs: T[]) returns T[]` | First occurrence of each element, order preserved. |
| `partition<T>(xs: T[], keep: Function(T) returns boolean) returns (T[], T[])` | Splits into (matching, not matching), order preserved in both. |

```freya run
import std::iter from std as iter

private function main() returns void:
    print(iter::take_while<integer>(
        (0..100).map(anonymous function (x: integer) returns integer => x),
        anonymous function (x: integer) returns boolean => x < 4).sum())
    print(iter::drop_while<integer>(
        [1, 2, 3, 1].map(anonymous function (x: integer) returns integer => x),
        anonymous function (x: integer) returns boolean => x < 3).sum())
    print(iter::scan<integer, integer>(
        [1, 2, 3].map(anonymous function (x: integer) returns integer => x), 0,
        anonymous function (acc: integer, x: integer) returns integer => acc + x).collect()[2])
    print(iter::range_step(0, 10, 3).sum())
    print(iter::range_step(10, 0, -3).sum())
    print(iter::repeat<integer>(7).take(3).sum())
    print(iter::cycle<integer>([1, 2]).take(5).sum())
    print(len(iter::chunks<integer>([1, 2, 3, 4, 5], 2)))
    print(len(iter::windows<integer>([1, 2, 3, 4], 3)))
    print(iter::unique<integer>([1, 1, 2, 1, 3]).sum())
    variable parts: (integer[], integer[]) =
        iter::partition<integer>([1, 2, 3, 4], anonymous function (x: integer) returns boolean => x % 2 == 0)
    print(parts.0.sum())
    print(parts.1.sum())
end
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
