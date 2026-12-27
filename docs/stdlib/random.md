# std/random

Seeded pseudo-random generation. The generator is xorshift64*
with a fixed default seed: an unseeded program draws the same
sequence on every run, and `seed` makes a sequence
reproducible. It is not cryptographic; use
[std/crypto](crypto.md) `random_bytes` for secrets.

```text
IMPORT std::random FROM std AS random
```

| Function | Semantics |
| --- | --- |
| `seed(value: integer) RETURNS void` | Reseeds the generator. Seed 0 selects the default state. |
| `integer(min: integer, max: integer) RETURNS integer` | Uniform in the inclusive range, without modulo bias. `min > max` is a runtime error. |
| `shuffle(MUTABLE VARIABLE xs: ARRAY OF T) WHERE T: typing::AnyType RETURNS void` | Fisher-Yates shuffle in place; the caller observes the new order through the shared array. |
| `choice(xs: ARRAY OF T) WHERE T: typing::AnyType RETURNS Maybe OF T` | A uniformly chosen element, or `None` for an empty array. |
| `sample(xs: ARRAY OF T, k: integer) WHERE T: typing::AnyType RETURNS ARRAY OF T` | `k` distinct elements in random order. `k` is clamped to the array length; a non-positive `k` yields an empty array. The input array is not modified. |
| `boolean() RETURNS boolean` | A uniformly chosen boolean. |

```freya run
IMPORT std::random FROM std AS random

PRIVATE FUNCTION main() RETURNS void:
    random::seed(42)
    MUTABLE VARIABLE deck: ARRAY OF integer = ARRAY 1, 2, 3, 4 END
    random::shuffle OF integer(deck)
    print(deck.sum())
    print(len(deck))
    print(random::choice OF integer(ARRAY 10 END).value_or(0))
    print(random::choice OF integer(ARRAY END).is_none())
    print(len(random::sample OF integer(ARRAY 1, 2, 3 END, 10)))
    print(len(random::sample OF integer(ARRAY 1, 2, 3 END, 0)))
    random::seed(42)
    VARIABLE first: boolean = random::boolean()
    random::seed(42)
    print(first EQUAL random::boolean())
END FUNCTION main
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
