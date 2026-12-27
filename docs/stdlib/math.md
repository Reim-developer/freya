# std/math

Math utilities, written in Freya.

```text
IMPORT std::math FROM std AS math
```

| Function | Semantics |
| --- | --- |
| `clamp(value: T, low: T, high: T) WHERE T: Ord RETURNS T` | `value` bounded to the `low..=high` range. |
| `sign(value: integer) RETURNS integer` | 1, -1, or 0. |
| `gcd(a: integer, b: integer) RETURNS integer` | Greatest common divisor of the absolute values. `gcd(0, 0)` is 0. |
| `lcm(a: integer, b: integer) RETURNS integer` | Least common multiple; 0 when either input is 0. Overflow of the result is a runtime error, like all `integer` arithmetic. |
| `pow_integer(base: integer, exponent: integer) RETURNS integer` | Integer power by squaring. A negative exponent fails an assertion; overflow is a runtime error. |
| `factorial(n: integer) RETURNS integer` | `n!`. A negative `n` fails an assertion; overflow is a runtime error. |
| `is_prime(n: integer) RETURNS boolean` | Trial division up to the square root. |
| `sum_to(n: integer) RETURNS integer` | `1 + 2 + ... + n` for `n >= 0`, computed in O(1). A negative `n` fails an assertion. |
| `lerp(a: float, b: float, t: float) RETURNS float` | Linear interpolation; `t` is not clamped. |
| `average(xs: ARRAY OF integer) RETURNS Maybe OF float` | Mean, or `None` for an empty array. |
| `median(xs: ARRAY OF integer) RETURNS Maybe OF float` | Median of a copy; the input order is preserved. For an even count the mean of the two middle values is returned. `None` for an empty array. |

The builtin math functions `abs`, `min`, `max`, `sqrt`, `floor`,
`ceil`, and `pow` are in [Builtins](../reference/builtins.md#math).

```freya run
IMPORT std::math FROM std AS math

PRIVATE FUNCTION main() RETURNS void:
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
// output:
// 10
// -1
// 12
// 12
// 1024
// 120
// true
// 5050
// 2.5
// 2
// 2
```

---

Previous: [std/strings](strings.md) | Next: [std/maybe](maybe.md)
