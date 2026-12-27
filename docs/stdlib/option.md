# std/option

`Option` combinators beyond the core methods, written in Freya.
The core methods (`is_some`, `is_none`, `value_or`, `map`,
`and_then`) are in [Core methods](core-methods.md#option-and-result).

```text
import std::option from std as option
```

| Function | Semantics |
| --- | --- |
| `zip<A, B>(a: Option<A>, b: Option<B>) returns Option<(A, B)>` | `Some` of the pair when both are `Some`, else `None`. |
| `flatten<T>(value: Option<Option<T>>) returns Option<T>` | Removes one level of nesting. |
| `filter<T>(value: Option<T>, keep: Function(T) returns boolean) returns Option<T>` | Keeps the value when the predicate holds, else `None`. |
| `or_else<T>(value: Option<T>, fallback: Function() returns Option<T>) returns Option<T>` | The value, or the lazily computed alternative. |
| `map_or<T, U>(value: Option<T>, fallback: U, f: Function(T) returns U) returns U` | Applies `f` to the value, or returns the fallback. |
| `contains<T: Eq>(value: Option<T>, target: T) returns boolean` | Whether the value is `Some(target)`. |
| `transpose<T, E>(value: Option<Result<T, E>>) returns Result<Option<T>, E>` | `Some(Failure(e))` becomes `Failure(e)`; `None` becomes `Success(None)`. |

```freya run
import std::option from std as option

private function main() returns void:
    print(option::zip<integer, integer>(Some(2), Some(3))
        .map(anonymous function (pair: (integer, integer)) returns integer => pair.0 * pair.1)
        .value_or(0))
    print(option::flatten<integer>(Some(Some(7))).value_or(0))
    print(option::filter<integer>(Some(4), anonymous function (n: integer) returns boolean => n % 2 == 0)
        .value_or(-1))
    variable missing: Option<integer> = None
    print(option::or_else<integer>(missing, anonymous function () returns Option<integer> => Some(9))
        .value_or(0))
    print(option::map_or<integer, string>(Some(1), "none",
        anonymous function (n: integer) returns string => "some"))
    print(option::contains<integer>(Some(3), 3))
    print(option::transpose<integer, string>(Some(Success(5))).value_or(None)
        .value_or(0))
end
// output:
// 6
// 7
// 4
// 9
// some
// true
// 5
```

---

Previous: [std/math](math.md) | Next: [std/result](result.md)
