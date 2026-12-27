# std/collections

Collection algorithms and containers, written in Freya.

```text
import std::collections from std as collections
```

## Sorted-array search

| Function | Semantics |
| --- | --- |
| `lower_bound(xs: T[], target: T) where T: Ord returns integer` | First index whose element is not less than `target`, in a sorted array. Returns `len(xs)` when every element is less. |
| `upper_bound(xs: T[], target: T) where T: Ord returns integer` | First index whose element is greater than `target`, in a sorted array. Returns `len(xs)` when no element is greater. |
| `binary_search(xs: T[], target: T) where T: Ord returns Option<integer>` | Index of `target` in a sorted array, or `None`. With duplicates the first matching index is returned. |

## Heap

`Heap` is a generic structure declared `where T: Ord`, a binary
max-heap. Construct with `heap_new() where T: Ord returns
Heap<T>`. Methods take the implement type argument explicitly,
as in `heap.push<integer>(value)`: `push(value: T) returns
void` and `pop() returns Option<T>` are O(log n);
`peek() returns Option<T>` is O(1); `size() returns integer`
and `is_empty() returns boolean` report occupancy.
`pop` and `peek` on an empty heap return `None`. `push` and `pop`
are `mutable variable self` methods, so the heap variable must be
declared `mutable variable`.

## Deque

`Deque` is a generic structure declared `where T:
typing::AnyType`, a double-ended queue over an array with a
head offset. Construct with `deque_new() where T:
typing::AnyType returns Deque<T>`. Methods take the implement
type argument explicitly, as in `deque.push_back<integer>(value)`:
`push_back(value)`, `push_front(value)`,
`pop_front() returns Option<T>`, `pop_back() returns Option<T>`,
`peek_front() returns Option<T>`, `peek_back() returns Option<T>`,
`to_array() returns T[]`, `clear()`, `size() returns integer`, and
`is_empty() returns boolean`. `push_back`, `pop_front`, and `pop_back`
are amortized O(1); `push_front` is O(n). The backing array
compacts when the dead prefix grows past half of it.

## Grouping

| Function | Semantics |
| --- | --- |
| `frequencies(xs: T[]) where T: Hash returns Map<T, integer>` | Counts occurrences of each element, in first-seen order. |
| `group_by(xs: T[], key: Function(T) returns K) where T: typing::AnyType, K: Hash returns Map<K, T[]>` | Groups elements by a key function, preserving first-seen key order and element order within each group. |

```freya run
import std::collections from std as collections

private function main() returns void:
    variable sorted: integer[] = [1, 2, 2, 4]
    print(collections::lower_bound<integer>(sorted, 2))
    print(collections::upper_bound<integer>(sorted, 2))
    print(collections::binary_search<integer>(sorted, 4).value_or(-1))
    mutable variable heap: collections::Heap<integer> = collections::heap_new<integer>()
    for n: integer in [5, 1, 9, 3]:
        heap.push<integer>(n)
    end
    print(heap.peek<integer>().value_or(0))
    print(heap.pop<integer>().value_or(0))
    mutable variable deque: collections::Deque<integer> = collections::deque_new<integer>()
    deque.push_back<integer>(2)
    deque.push_front<integer>(1)
    deque.push_back<integer>(3)
    print(deque.to_array<integer>().sum())
    print(collections::frequencies<string>(["a", "b", "a"])["a"])
    variable groups: Map<integer, integer[]> =
        collections::group_by<integer, integer>([1, 2, 3, 4], anonymous function (n: integer) returns integer => n % 2)
    print(groups[0].sum())
end
// output:
// 1
// 3
// 3
// 9
// 9
// 6
// 2
// 6
```

---

Previous: [Core methods](core-methods.md) | Next: [std/strings](strings.md)
