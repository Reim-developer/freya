# std/collections

Collection algorithms and containers, written in Freya.

```text
import std::collections from std as collections
```

## Sorted-array search

| Function | Semantics |
| --- | --- |
| `lower_bound<T: Ord>(xs: T[], target: T) -> int` | First index whose element is not less than `target`, in a sorted array. Returns `len(xs)` when every element is less. |
| `upper_bound<T: Ord>(xs: T[], target: T) -> int` | First index whose element is greater than `target`, in a sorted array. Returns `len(xs)` when no element is greater. |
| `binary_search<T: Ord>(xs: T[], target: T) -> Option<int>` | Index of `target` in a sorted array, or `None`. With duplicates the first matching index is returned. |

## Heap

`Heap<T: Ord>` is a binary max-heap. Construct with
`heap_new<T: Ord>() -> Heap<T>`. Methods take explicit type
arguments: `push<T>(value: T) -> void` and `pop<T>() -> Option<T>`
are O(log n); `peek<T>() -> Option<T>` is O(1);
`size<T>() -> int` and `is_empty<T>() -> bool` report occupancy.
`pop` and `peek` on an empty heap return `None`. `push` and `pop`
are `mutable var self` methods, so the heap variable must be
declared `mutable var`.

## Deque

`Deque<T>` is a double-ended queue over an array with a head
offset. Construct with `deque_new<T>() -> Deque<T>`. Methods:
`push_back<T>(value)`, `push_front<T>(value)`,
`pop_front<T>() -> Option<T>`, `pop_back<T>() -> Option<T>`,
`peek_front<T>() -> Option<T>`, `peek_back<T>() -> Option<T>`,
`to_array<T>() -> T[]`, `clear<T>()`, `size<T>() -> int`, and
`is_empty<T>() -> bool`. `push_back`, `pop_front`, and `pop_back`
are amortized O(1); `push_front` is O(n). The backing array
compacts when the dead prefix grows past half of it.

## Grouping

| Function | Semantics |
| --- | --- |
| `frequencies<T: Hash>(xs: T[]) -> Map<T, int>` | Counts occurrences of each element, in first-seen order. |
| `group_by<T, K: Hash>(xs: T[], key: Function(T) -> K) -> Map<K, T[]>` | Groups elements by a key function, preserving first-seen key order and element order within each group. |

```freya run
import std::collections from std as collections

private function main() -> void:
    var sorted: int[] = [1, 2, 2, 4]
    print(collections::lower_bound<int>(sorted, 2))
    print(collections::upper_bound<int>(sorted, 2))
    print(collections::binary_search<int>(sorted, 4).unwrap_or(-1))
    mutable var heap: collections::Heap<int> = collections::heap_new<int>()
    for n: int in [5, 1, 9, 3]:
        heap.push<int>(n)
    end
    print(heap.peek<int>().unwrap_or(0))
    print(heap.pop<int>().unwrap_or(0))
    mutable var deque: collections::Deque<int> = collections::deque_new<int>()
    deque.push_back<int>(2)
    deque.push_front<int>(1)
    deque.push_back<int>(3)
    print(deque.to_array<int>().sum())
    print(collections::frequencies<string>(["a", "b", "a"])["a"])
    var groups: Map<int, int[]> =
        collections::group_by<int, int>([1, 2, 3, 4], anonymous function (n: int) -> int => n % 2)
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
