# std/random

Seeded pseudo-random generation. The generator is xorshift64*
with a fixed default seed: an unseeded program draws the same
sequence on every run, and `seed` makes a sequence
reproducible. It is not cryptographic; use
[std/crypto](crypto.md) `random_bytes` for secrets.

```text
import std::random from std as random
```

| Function | Semantics |
| --- | --- |
| `seed(value: int) -> void` | Reseeds the generator. Seed 0 selects the default state. |
| `int(min: int, max: int) -> int` | Uniform in the inclusive range, without modulo bias. `min > max` is a runtime error. |
| `shuffle<T>(mutable var xs: T[]) -> void` | Fisher-Yates shuffle in place; the caller observes the new order through the shared array. |
| `choice<T>(xs: T[]) -> Option<T>` | A uniformly chosen element, or `None` for an empty array. |
| `sample<T>(xs: T[], k: int) -> T[]` | `k` distinct elements in random order. `k` is clamped to the array length; a non-positive `k` yields an empty array. The input array is not modified. |
| `boolean() -> bool` | A uniformly chosen boolean. |

```freya run
import std::random from std as random

private function main() -> void:
    random::seed(42)
    mutable var deck: int[] = [1, 2, 3, 4]
    random::shuffle<int>(deck)
    print(deck.sum())
    print(len(deck))
    print(random::choice<int>([10]).unwrap_or(0))
    print(random::choice<int>([]).is_none())
    print(len(random::sample<int>([1, 2, 3], 10)))
    print(len(random::sample<int>([1, 2, 3], 0)))
    random::seed(42)
    var first: bool = random::boolean()
    random::seed(42)
    print(first == random::boolean())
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
