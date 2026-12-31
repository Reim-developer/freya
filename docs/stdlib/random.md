# std/random

Seeded pseudo-random generation. The generator is xorshift64*
with a fixed default seed: an unseeded program draws the same
sequence on every run, and `seed` makes a sequence
reproducible. It is not cryptographic; use
[std/crypto](crypto.md) `random_bytes` for secrets.

```text
FROM std IMPORT random
```

| Function | Semantics |
| --- | --- |
| `seed(IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE void` | Reseeds the generator. Seed 0 selects the default state. |
| `integer(IMMUTABLE VALUE min: integer, IMMUTABLE VALUE max: integer) RETURNS IMMUTABLE VALUE integer` | Uniform in the inclusive range, without modulo bias. `min > max` is a runtime error. |
| `shuffle(IMMUTABLE REFERENCE xs: ARRAY OF T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE void` | Fisher-Yates shuffle in place through a reference parameter; the caller observes the new order in its own array place. |
| `choice(IMMUTABLE VALUE xs: ARRAY OF T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE Maybe OF T` | A uniformly chosen element, or `None` for an empty array. |
| `sample(IMMUTABLE VALUE xs: ARRAY OF T, IMMUTABLE VALUE k: integer) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE ARRAY OF T` | `k` distinct elements in random order. `k` is clamped to the array length; a non-positive `k` yields an empty array. The input array is not modified. |
| `boolean() RETURNS IMMUTABLE VALUE boolean` | A uniformly chosen boolean. |

```freya run
FROM std IMPORT random

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    random::seed(42)

    MUTABLE VALUE VARIABLE deck: ARRAY OF integer = ARRAY 1, 2, 3, 4 END

    random::shuffle OF integer(deck)
    print(deck.sum())
    print(len(deck))
    print(random::choice OF integer(ARRAY 10 END).value_or(0))
    print(random::choice OF integer(ARRAY END).is_none())
    print(len(random::sample OF integer(ARRAY 1, 2, 3 END, 10)))
    print(len(random::sample OF integer(ARRAY 1, 2, 3 END, 0)))
    random::seed(42)

    IMMUTABLE VALUE VARIABLE first: boolean = random::boolean()

    random::seed(42)
    print(first EQUAL random::boolean())
END FUNCTION main
```

**Results**

```text
10
4
10
true
3
0
true
```

The shuffle order itself is reproducible after seeding, but only
the permutation invariant is shown here: exact sequences are an
implementation detail of the generator, not a documented contract.

---

Previous: [std/path](path.md) | Next: [std/time](time.md)
