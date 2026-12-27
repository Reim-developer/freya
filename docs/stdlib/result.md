# std/result

`Result` combinators beyond the core methods, written in Freya.
The core methods (`is_success`, `is_failure`, `value_or`, `map`,
`and_then`) are in [Core methods](core-methods.md#option-and-result).

```text
import std::result from std as result
```

| Function | Semantics |
| --- | --- |
| `map_err(value: Result<T, E>, f: Function(E) returns F) where T: typing::AnyType, E: typing::AnyType, F: typing::AnyType returns Result<T, F>` | Transforms the error when present. |
| `or_else(value: Result<T, E>, fallback: Function(E) returns Result<T, E>) where T: typing::AnyType, E: typing::AnyType returns Result<T, E>` | The value, or the fallback computed from the error. |
| `value_or_else(value: Result<T, E>, fallback: Function(E) returns T) where T: typing::AnyType, E: typing::AnyType returns T` | The value, or the fallback computed from the error. |
| `is_success_and(value: Result<T, E>, check: Function(T) returns boolean) where T: typing::AnyType, E: typing::AnyType returns boolean` | Whether the value is `Success` and passes the check. |
| `transpose(value: Result<Option<T>, E>) where T: typing::AnyType, E: typing::AnyType returns Option<Result<T, E>>` | `Success(None)` becomes `None`; `Failure(e)` becomes `Some(Failure(e))`. |
| `collect(values: Result<T, E>[]) where T: typing::AnyType, E: typing::AnyType returns Result<T[], E>` | Collects results into one `Result` of an array, stopping at the first `Failure`. |

```freya run
import std::result from std as result

private function main() returns void:
    variable bad: Result<integer, string> = Failure("bad")
    print(result::map_err<integer, string, string>(bad,
        anonymous function (e: string) returns string => e + "!").is_failure())
    print(result::or_else<integer, string>(bad,
        anonymous function (e: string) returns Result<integer, string> => Success(7)).value_or(0))
    print(result::value_or_else<integer, string>(bad,
        anonymous function (e: string) returns integer => len(e)))
    print(result::is_success_and<integer, string>(Success(4),
        anonymous function (n: integer) returns boolean => n % 2 == 0))
    print(result::transpose<integer, string>(Success(Some(5)))
        .map(anonymous function (r: Result<integer, string>) returns integer => r.value_or(0))
        .value_or(-1))
    print(result::collect<integer, string>([Success(1), Success(2)])
        .value_or([]).sum())
    print(result::collect<integer, string>([Success(1), Failure("x")]).is_failure())
end
// output:
// true
// 7
// 3
// true
// 5
// 3
// true
```

---

Previous: [std/option](option.md) | Next: [std/iter](iter.md)
