# std/collections

Collection algorithms and containers, written in Freya.

```text
FROM std IMPORT collections
```

## Sorted-array search

| Function | Semantics |
| --- | --- |
| `lower_bound(IMMUTABLE VALUE xs: ARRAY OF T, IMMUTABLE VALUE target: T) WHERE T: Ord RETURNS IMMUTABLE VALUE integer` | First index whose element is not less than `target`, in a sorted array. Returns `len(xs)` when every element is less. |
| `upper_bound(IMMUTABLE VALUE xs: ARRAY OF T, IMMUTABLE VALUE target: T) WHERE T: Ord RETURNS IMMUTABLE VALUE integer` | First index whose element is greater than `target`, in a sorted array. Returns `len(xs)` when no element is greater. |
| `binary_search(IMMUTABLE VALUE xs: ARRAY OF T, IMMUTABLE VALUE target: T) WHERE T: Ord RETURNS IMMUTABLE VALUE Maybe OF integer` | Index of `target` in a sorted array, or `None`. With duplicates the first matching index is returned. |

## Heap

`Heap` is a generic structure declared `WHERE T: Ord`, a binary
max-heap. Construct with `heap_new() WHERE T: Ord RETURNS IMMUTABLE VALUE Heap OF T`. Methods take the implement type argument explicitly,
as in `heap.push OF integer(value)`: `push(IMMUTABLE VALUE value: T) RETURNS IMMUTABLE VALUE void` and `pop() RETURNS IMMUTABLE VALUE Maybe OF T` are O(log n);
`peek() RETURNS IMMUTABLE VALUE Maybe OF T` is O(1); `size() RETURNS IMMUTABLE VALUE integer`
and `is_empty() RETURNS IMMUTABLE VALUE boolean` report occupancy.
`pop` and `peek` on an empty heap return `None`. `push` and `pop`
are `MUTABLE VALUE SELF` methods, so the heap variable must be
declared `MUTABLE VALUE VARIABLE`.

## Deque

`Deque` is a generic structure declared `WHERE T:
typing::AnyType`, a double-ended queue over an array with a
head offset. Construct with `deque_new() WHERE T:
typing::AnyType RETURNS IMMUTABLE VALUE Deque OF T`. Methods take the implement
type argument explicitly, as in `deque.push_back OF integer(value)`:
`push_back(value)`, `push_front(value)`,
`pop_front() RETURNS IMMUTABLE VALUE Maybe OF T`, `pop_back() RETURNS IMMUTABLE VALUE Maybe OF T`,
`peek_front() RETURNS IMMUTABLE VALUE Maybe OF T`, `peek_back() RETURNS IMMUTABLE VALUE Maybe OF T`,
`to_array() RETURNS IMMUTABLE VALUE ARRAY OF T`, `clear()`, `size() RETURNS IMMUTABLE VALUE integer`, and
`is_empty() RETURNS IMMUTABLE VALUE boolean`. `push_back`, `pop_front`, and `pop_back`
are amortized O(1); `push_front` is O(n). The backing array
compacts when the dead prefix grows past half of it.

## Grouping

| Function | Semantics |
| --- | --- |
| `frequencies(IMMUTABLE VALUE xs: ARRAY OF T) WHERE T: Hash RETURNS IMMUTABLE VALUE Map OF T TO integer` | Counts occurrences of each element, in first-seen order. |
| `group_by(IMMUTABLE VALUE xs: ARRAY OF T, IMMUTABLE VALUE key: Function(IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE K) WHERE T: typing::AnyType, K: Hash RETURNS IMMUTABLE VALUE Map OF K TO (ARRAY OF T)` | Groups elements by a key function, preserving first-seen key order and element order within each group. |

```freya run
FROM std IMPORT collections

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE sorted: ARRAY OF integer = ARRAY 1, 2, 2, 4 END

    print(collections::lower_bound OF integer(sorted, 2))
    print(collections::upper_bound OF integer(sorted, 2))
    print(collections::binary_search OF integer(sorted, 4).value_or(-1))

    MUTABLE VALUE VARIABLE heap: collections::Heap OF integer = collections::heap_new OF integer()

    FOR IMMUTABLE VALUE n: integer IN ARRAY 5, 1, 9, 3 END:
        heap.push OF integer(n)
    END

    print(heap.peek OF integer().value_or(0))
    print(heap.pop OF integer().value_or(0))

    MUTABLE VALUE VARIABLE deque: collections::Deque OF integer = collections::deque_new OF integer()

    deque.push_back OF integer(2)
    deque.push_front OF integer(1)
    deque.push_back OF integer(3)
    print(deque.to_array OF integer().sum())
    print(collections::frequencies OF string(ARRAY "a", "b", "a" END) AT "a")

    IMMUTABLE VALUE VARIABLE groups: Map OF integer TO (ARRAY OF integer) =
        collections::group_by OF integer AND integer(ARRAY 1, 2, 3, 4 END, ANONYMOUS FUNCTION (IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer THEN n % 2)

    print(groups AT 0.sum())
END FUNCTION main
```

**Results**

```text
1
3
3
9
9
6
2
6
```

---

Previous: [Core methods](core-methods.md) | Next: [std/strings](strings.md)
