# std/math

Math utilities, written in Freya.

```text
FROM std IMPORT math
```

| Function | Semantics |
| --- | --- |
| `clamp(IMMUTABLE VALUE value: T, IMMUTABLE VALUE low: T, IMMUTABLE VALUE high: T) WHERE T: Ord RETURNS IMMUTABLE VALUE T` | `value` bounded to the `low..=high` range. |
| `sign(IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE integer` | 1, -1, or 0. |
| `gcd(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer` | Greatest common divisor of the absolute values. `gcd(0, 0)` is 0. |
| `lcm(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer` | Least common multiple; 0 when either input is 0. Overflow of the result is a runtime error, like all `integer` arithmetic. |
| `pow_integer(IMMUTABLE VALUE base: integer, IMMUTABLE VALUE exponent: integer) RETURNS IMMUTABLE VALUE integer` | Integer power by squaring. A negative exponent fails an assertion; overflow is a runtime error. |
| `factorial(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer` | `n!`. A negative `n` fails an assertion; overflow is a runtime error. |
| `is_prime(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE boolean` | Trial division up to the square root. |
| `sum_to(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer` | `1 + 2 + ... + n` for `n >= 0`, computed in O(1). A negative `n` fails an assertion. |
| `lerp(IMMUTABLE VALUE a: float, IMMUTABLE VALUE b: float, IMMUTABLE VALUE t: float) RETURNS IMMUTABLE VALUE float` | Linear interpolation; `t` is not clamped. |
| `average(IMMUTABLE VALUE xs: ARRAY OF integer) RETURNS IMMUTABLE VALUE Maybe OF float` | Mean, or `None` for an empty array. |
| `median(IMMUTABLE VALUE xs: ARRAY OF integer) RETURNS IMMUTABLE VALUE Maybe OF float` | Median of a copy; the input order is preserved. For an even count the mean of the two middle values is returned. `None` for an empty array. |

The builtin math functions `abs`, `min`, `max`, `sqrt`, `floor`,
`ceil`, and `pow` are in [Builtins](../reference/builtins.md#math).

```freya run
FROM std IMPORT math

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(math::clamp OF integer(42, 0, 10))
    print(math::sign(-7))
    print(math::gcd(48, 36))
    print(math::lcm(4, 6))
    print(math::pow_integer(2, 10))
    print(math::factorial(5))
    print(math::is_prime(97))
    print(math::sum_to(100))
    print(math::lerp(0.0, 10.0, 0.25))
    print(math::average(ARRAY 1, 2, 3 END).value_or(0.0))
    print(math::median(ARRAY 3, 1, 2 END).value_or(0.0))
END FUNCTION main
```

**Results**

```text
10
-1
12
12
1024
120
true
5050
2.5
2
2
```

---

Previous: [std/strings](strings.md) | Next: [std/maybe](maybe.md)
