# std/maybe

`Maybe` combinators beyond the core methods, written in Freya.
The core methods (`is_some`, `is_none`, `value_or`, `map`,
`and_then`) are in [Core methods](core-methods.md#maybe-and-result).

```text
IMPORT std::maybe FROM std AS maybe
```

| Function | Semantics |
| --- | --- |
| `zip(a: Maybe OF A, b: Maybe OF B) WHERE A: typing::AnyType, B: typing::AnyType RETURNS Maybe OF (A, B)` | `Some` of the pair when both are `Some`, else `None`. |
| `flatten(value: Maybe OF (Maybe OF T)) WHERE T: typing::AnyType RETURNS Maybe OF T` | Removes one level of nesting. |
| `filter(value: Maybe OF T, keep: Function(T) RETURNS boolean) WHERE T: typing::AnyType RETURNS Maybe OF T` | Keeps the value when the predicate holds, else `None`. |
| `or_else(value: Maybe OF T, fallback: Function() RETURNS Maybe OF T) WHERE T: typing::AnyType RETURNS Maybe OF T` | The value, or the lazily computed alternative. |
| `map_or(value: Maybe OF T, fallback: U, f: Function(T) RETURNS U) WHERE T: typing::AnyType, U: typing::AnyType RETURNS U` | Applies `f` to the value, or returns the fallback. |
| `contains(value: Maybe OF T, target: T) WHERE T: Eq RETURNS boolean` | Whether the value is `Some(target)`. |
| `transpose(value: Maybe OF (Result OF T AND E)) WHERE T: typing::AnyType, E: typing::AnyType RETURNS Result OF (Maybe OF T) AND E` | `Some(Failure(e))` becomes `Failure(e)`; `None` becomes `Success(None)`. |

```freya run
IMPORT std::maybe FROM std AS maybe

PRIVATE FUNCTION main() RETURNS void:
    print(maybe::zip OF integer AND integer(Some(2), Some(3))
        .map(ANONYMOUS FUNCTION (pair: (integer, integer)) RETURNS integer THEN pair.0 * pair.1)
        .value_or(0))
    print(maybe::flatten OF integer(Some(Some(7))).value_or(0))
    print(maybe::filter OF integer(Some(4), ANONYMOUS FUNCTION (n: integer) RETURNS boolean THEN n % 2 EQUAL 0)
        .value_or(-1))
    VARIABLE missing: Maybe OF integer = None
    print(maybe::or_else OF integer(missing, ANONYMOUS FUNCTION () RETURNS Maybe OF integer THEN Some(9))
        .value_or(0))
    print(maybe::map_or OF integer AND string(Some(1), "none",
        ANONYMOUS FUNCTION (n: integer) RETURNS string THEN "some"))
    print(maybe::contains OF integer(Some(3), 3))
    print(maybe::transpose OF integer AND string(Some(Success(5))).value_or(None)
        .value_or(0))
END FUNCTION main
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
