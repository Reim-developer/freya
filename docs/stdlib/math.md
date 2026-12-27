# std/math

Math utilities, written in Freya.

```text
import std::math from std as math
```

| Function | Semantics |
| --- | --- |
| `clamp(value: T, low: T, high: T) where T: Ord returns T` | `value` bounded to the `low..=high` range. |
| `sign(value: integer) returns integer` | 1, -1, or 0. |
| `gcd(a: integer, b: integer) returns integer` | Greatest common divisor of the absolute values. `gcd(0, 0)` is 0. |
| `lcm(a: integer, b: integer) returns integer` | Least common multiple; 0 when either input is 0. Overflow of the result is a runtime error, like all `integer` arithmetic. |
| `pow_integer(base: integer, exponent: integer) returns integer` | Integer power by squaring. A negative exponent fails an assertion; overflow is a runtime error. |
| `factorial(n: integer) returns integer` | `n!`. A negative `n` fails an assertion; overflow is a runtime error. |
| `is_prime(n: integer) returns boolean` | Trial division up to the square root. |
| `sum_to(n: integer) returns integer` | `1 + 2 + ... + n` for `n >= 0`, computed in O(1). A negative `n` fails an assertion. |
| `lerp(a: float, b: float, t: float) returns float` | Linear interpolation; `t` is not clamped. |
| `average(xs: integer[]) returns Option<float>` | Mean, or `None` for an empty array. |
| `median(xs: integer[]) returns Option<float>` | Median of a copy; the input order is preserved. For an even count the mean of the two middle values is returned. `None` for an empty array. |

The builtin math functions `abs`, `min`, `max`, `sqrt`, `floor`,
`ceil`, and `pow` are in [Builtins](../reference/builtins.md#math).

```freya run
import std::math from std as math

private function main() returns void:
    print(math::clamp<integer>(42, 0, 10))
    print(math::sign(-7))
    print(math::gcd(48, 36))
    print(math::lcm(4, 6))
    print(math::pow_integer(2, 10))
    print(math::factorial(5))
    print(math::is_prime(97))
    print(math::sum_to(100))
    print(math::lerp(0.0, 10.0, 0.25))
    print(math::average([1, 2, 3]).value_or(0.0))
    print(math::median([3, 1, 2]).value_or(0.0))
end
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

Previous: [std/strings](strings.md) | Next: [std/option](option.md)
