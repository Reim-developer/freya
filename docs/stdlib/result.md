# std/result

`Result` combinators beyond the core methods, written in Freya.
The core methods (`is_success`, `is_failure`, `value_or`, `map`,
`and_then`) are in [Core methods](core-methods.md#maybe-and-result).

```text
FROM std IMPORT result
```

| Function | Semantics |
| --- | --- |
| `map_err(IMMUTABLE VALUE value: Result OF T AND E, IMMUTABLE VALUE f: Function(IMMUTABLE VALUE E) RETURNS IMMUTABLE VALUE F) WHERE T: typing::AnyType, E: typing::AnyType, F: typing::AnyType RETURNS IMMUTABLE VALUE Result OF T AND F` | Transforms the error when present. |
| `or_else(IMMUTABLE VALUE value: Result OF T AND E, IMMUTABLE VALUE fallback: Function(IMMUTABLE VALUE E) RETURNS IMMUTABLE VALUE Result OF T AND E) WHERE T: typing::AnyType, E: typing::AnyType RETURNS IMMUTABLE VALUE Result OF T AND E` | The value, or the fallback computed from the error. |
| `value_or_else(IMMUTABLE VALUE value: Result OF T AND E, IMMUTABLE VALUE fallback: Function(IMMUTABLE VALUE E) RETURNS IMMUTABLE VALUE T) WHERE T: typing::AnyType, E: typing::AnyType RETURNS IMMUTABLE VALUE T` | The value, or the fallback computed from the error. |
| `is_success_and(IMMUTABLE VALUE value: Result OF T AND E, IMMUTABLE VALUE check: Function(IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE boolean) WHERE T: typing::AnyType, E: typing::AnyType RETURNS IMMUTABLE VALUE boolean` | Whether the value is `Success` and passes the check. |
| `transpose(IMMUTABLE VALUE value: Result OF (Maybe OF T) AND E) WHERE T: typing::AnyType, E: typing::AnyType RETURNS IMMUTABLE VALUE Maybe OF (Result OF T AND E)` | `Success(None)` becomes `None`; `Failure(e)` becomes `Some(Failure(e))`. |
| `collect(IMMUTABLE VALUE values: ARRAY OF (Result OF T AND E)) WHERE T: typing::AnyType, E: typing::AnyType RETURNS IMMUTABLE VALUE Result OF (ARRAY OF T) AND E` | Collects results into one `Result` of an array, stopping at the first `Failure`. |

```freya run
FROM std IMPORT result

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE bad: Result OF integer AND string = Failure("bad")

    print(result::map_err OF integer AND string AND string(bad,
        ANONYMOUS FUNCTION (IMMUTABLE VALUE e: string) RETURNS IMMUTABLE VALUE string THEN e + "!").is_failure())
    print(result::or_else OF integer AND string(bad,
        ANONYMOUS FUNCTION (IMMUTABLE VALUE e: string) RETURNS IMMUTABLE VALUE Result OF integer AND string THEN Success(7)).value_or(0))
    print(result::value_or_else OF integer AND string(bad,
        ANONYMOUS FUNCTION (IMMUTABLE VALUE e: string) RETURNS IMMUTABLE VALUE integer THEN len(e)))
    print(result::is_success_and OF integer AND string(Success(4),
        ANONYMOUS FUNCTION (IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE boolean THEN n % 2 EQUAL 0))
    print(result::transpose OF integer AND string(Success(Some(5)))
        .map(ANONYMOUS FUNCTION (IMMUTABLE VALUE r: Result OF integer AND string) RETURNS IMMUTABLE VALUE integer THEN r.value_or(0))
        .value_or(-1))
    print(result::collect OF integer AND string(ARRAY Success(1), Success(2) END)
        .value_or(ARRAY END).sum())
    print(result::collect OF integer AND string(ARRAY Success(1), Failure("x") END).is_failure())
END FUNCTION main
```

**Results**

```text
true
7
3
true
5
3
true
```

---

Previous: [std/maybe](maybe.md) | Next: [std/iter](iter.md)
