# std/option

`Option` combinators beyond the core methods, written in Freya.
The core methods (`is_some`, `is_none`, `value_or`, `map`,
`and_then`) are in [Core methods](core-methods.md#option-and-result).

```text
IMPORT std::option FROM std AS option
```

| Function | Semantics |
| --- | --- |
| `zip(a: Option OF A, b: Option OF B) WHERE A: typing::AnyType, B: typing::AnyType RETURNS Option OF (A, B)` | `Some` of the pair when both are `Some`, else `None`. |
| `flatten(value: Option OF Option OF T) WHERE T: typing::AnyType RETURNS Option OF T` | Removes one level of nesting. |
| `filter(value: Option OF T, keep: Function(T) RETURNS boolean) WHERE T: typing::AnyType RETURNS Option OF T` | Keeps the value when the predicate holds, else `None`. |
| `or_else(value: Option OF T, fallback: Function() RETURNS Option OF T) WHERE T: typing::AnyType RETURNS Option OF T` | The value, or the lazily computed alternative. |
| `map_or(value: Option OF T, fallback: U, f: Function(T) RETURNS U) WHERE T: typing::AnyType, U: typing::AnyType RETURNS U` | Applies `f` to the value, or returns the fallback. |
| `contains(value: Option OF T, target: T) WHERE T: Eq RETURNS boolean` | Whether the value is `Some(target)`. |
| `transpose(value: Option OF Result OF T AND E) WHERE T: typing::AnyType, E: typing::AnyType RETURNS Result OF Option OF T AND E` | `Some(Failure(e))` becomes `Failure(e)`; `None` becomes `Success(None)`. |

```freya run
IMPORT std::option FROM std AS option

PRIVATE FUNCTION main() RETURNS void:
    print(option::zip OF integer AND integer(Some(2), Some(3))
        .map(ANONYMOUS FUNCTION (pair: (integer, integer)) RETURNS integer THEN pair.0 * pair.1)
        .value_or(0))
    print(option::flatten OF integer(Some(Some(7))).value_or(0))
    print(option::filter OF integer(Some(4), ANONYMOUS FUNCTION (n: integer) RETURNS boolean THEN n % 2 EQUAL 0)
        .value_or(-1))
    VARIABLE missing: Option OF integer = None
    print(option::or_else OF integer(missing, ANONYMOUS FUNCTION () RETURNS Option OF integer THEN Some(9))
        .value_or(0))
    print(option::map_or OF integer AND string(Some(1), "none",
        ANONYMOUS FUNCTION (n: integer) RETURNS string THEN "some"))
    print(option::contains OF integer(Some(3), 3))
    print(option::transpose OF integer AND string(Some(Success(5))).value_or(None)
        .value_or(0))
END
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
