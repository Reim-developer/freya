# std/result

`Result` combinators beyond the core methods, written in Freya.
The core methods (`is_ok`, `unwrap_or`, `expect`, `map`,
`and_then`) are in [Core methods](core-methods.md#option-and-result).

```text
import std::result from std as result
```

| Function | Semantics |
| --- | --- |
| `map_err<T, E, F>(value: Result<T, E>, f: Function(E) -> F) -> Result<T, F>` | Transforms the error when present. |
| `or_else<T, E>(value: Result<T, E>, fallback: Function(E) -> Result<T, E>) -> Result<T, E>` | The value, or the fallback computed from the error. |
| `unwrap_or_else<T, E>(value: Result<T, E>, fallback: Function(E) -> T) -> T` | The value, or the fallback computed from the error. |
| `is_ok_and<T, E>(value: Result<T, E>, check: Function(T) -> boolean) -> boolean` | Whether the value is `Ok` and passes the check. |
| `transpose<T, E>(value: Result<Option<T>, E>) -> Option<Result<T, E>>` | `Ok(None)` becomes `None`; `Err(e)` becomes `Some(Err(e))`. |
| `collect<T, E>(values: Result<T, E>[]) -> Result<T[], E>` | Collects results into one `Result` of an array, stopping at the first `Err`. |

```freya run
import std::result from std as result

private function main() -> void:
    variable bad: Result<integer, string> = Err("bad")
    print(result::map_err<integer, string, string>(bad,
        anonymous function (e: string) -> string => e + "!").is_err())
    print(result::or_else<integer, string>(bad,
        anonymous function (e: string) -> Result<integer, string> => Ok(7)).unwrap_or(0))
    print(result::unwrap_or_else<integer, string>(bad,
        anonymous function (e: string) -> integer => len(e)))
    print(result::is_ok_and<integer, string>(Ok(4),
        anonymous function (n: integer) -> boolean => n % 2 == 0))
    print(result::transpose<integer, string>(Ok(Some(5)))
        .map(anonymous function (r: Result<integer, string>) -> integer => r.unwrap_or(0))
        .unwrap_or(-1))
    print(result::collect<integer, string>([Ok(1), Ok(2)])
        .unwrap_or([]).sum())
    print(result::collect<integer, string>([Ok(1), Err("x")]).is_err())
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
