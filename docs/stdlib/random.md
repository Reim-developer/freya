# std/random

Random helpers over the native `std.random_int` primitive, written
in Freya. Seed with `std.random_seed` for reproducible sequences;
the generator is not cryptographic. The native primitives are in
[The native std namespace](native.md#functions).

```text
import "std/random.frey" as random
```

| Function | Semantics |
| --- | --- |
| `shuffle<T>(var xs: T[]) -> void` | Fisher-Yates shuffle in place; the caller observes the new order through the shared array. |
| `choice<T>(xs: T[]) -> Option<T>` | A uniformly chosen element, or `None` for an empty array. |
| `sample<T>(xs: T[], k: int) -> T[]` | `k` distinct elements in random order. `k` is clamped to the array length; a non-positive `k` yields an empty array. The input array is not modified. |
| `boolean() -> bool` | A uniformly chosen boolean. |

```freya run
import "std/random.frey" as random

function main() -> void:
    std.random_seed(42)
    var deck: int[] = [1, 2, 3, 4]
    random.shuffle<int>(deck)
    print(deck.sum())
    print(len(deck))
    print(random.choice<int>([10]).unwrap_or(0))
    print(random.choice<int>([]).is_none())
    print(len(random.sample<int>([1, 2, 3], 10)))
    print(len(random.sample<int>([1, 2, 3], 0)))
    std.random_seed(42)
    let first: bool = random.boolean()
    std.random_seed(42)
    print(first == random.boolean())
end
// output:
// 10
// 4
// 10
// true
// 3
// 0
// true
```

The shuffle order itself is reproducible after seeding, but only
the permutation invariant is shown here: exact sequences are an
implementation detail of the generator, not a documented contract.

---

Previous: [std/path](path.md) | Next: [std/time](time.md)
