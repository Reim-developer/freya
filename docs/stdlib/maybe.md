# std/maybe

`Maybe` combinators beyond the core methods, written in Freya.
The core methods (`is_some`, `is_none`, `value_or`, `map`,
`and_then`) are in [Core methods](core-methods.md#maybe-and-result).

```text
FROM std IMPORT maybe
```

| Function | Semantics |
| --- | --- |
| `zip(IMMUTABLE VALUE a: Maybe OF A, IMMUTABLE VALUE b: Maybe OF B) WHERE A: typing::AnyType, B: typing::AnyType RETURNS IMMUTABLE VALUE Maybe OF (A, B)` | `Some` of the pair when both are `Some`, else `None`. |
| `flatten(IMMUTABLE VALUE value: Maybe OF (Maybe OF T)) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE Maybe OF T` | Removes one level of nesting. |
| `filter(IMMUTABLE VALUE value: Maybe OF T, IMMUTABLE VALUE keep: Function(IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE boolean) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE Maybe OF T` | Keeps the value when the predicate holds, else `None`. |
| `or_else(IMMUTABLE VALUE value: Maybe OF T, IMMUTABLE VALUE fallback: Function() RETURNS IMMUTABLE VALUE Maybe OF T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE Maybe OF T` | The value, or the lazily computed alternative. |
| `map_or(IMMUTABLE VALUE value: Maybe OF T, IMMUTABLE VALUE fallback: U, IMMUTABLE VALUE f: Function(IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE U) WHERE T: typing::AnyType, U: typing::AnyType RETURNS IMMUTABLE VALUE U` | Applies `f` to the value, or returns the fallback. |
| `contains(IMMUTABLE VALUE value: Maybe OF T, IMMUTABLE VALUE target: T) WHERE T: Eq RETURNS IMMUTABLE VALUE boolean` | Whether the value is `Some(target)`. |
| `transpose(IMMUTABLE VALUE value: Maybe OF (Result OF T AND E)) WHERE T: typing::AnyType, E: typing::AnyType RETURNS IMMUTABLE VALUE Result OF (Maybe OF T) AND E` | `Some(Failure(e))` becomes `Failure(e)`; `None` becomes `Success(None)`. |

```freya run
FROM std IMPORT maybe

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(maybe::zip OF integer AND integer(Some(2), Some(3))
        .map(ANONYMOUS FUNCTION (IMMUTABLE VALUE pair: (integer, integer)) RETURNS IMMUTABLE VALUE integer THEN pair.0 * pair.1)
        .value_or(0))
    print(maybe::flatten OF integer(Some(Some(7))).value_or(0))
    print(maybe::filter OF integer(Some(4), ANONYMOUS FUNCTION (IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE boolean THEN n % 2 EQUAL 0)
        .value_or(-1))

    IMMUTABLE VALUE VARIABLE missing: Maybe OF integer = None

    print(maybe::or_else OF integer(missing, ANONYMOUS FUNCTION () RETURNS IMMUTABLE VALUE Maybe OF integer THEN Some(9))
        .value_or(0))
    print(maybe::map_or OF integer AND string(Some(1), "none",
        ANONYMOUS FUNCTION (IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE string THEN "some"))
    print(maybe::contains OF integer(Some(3), 3))
    print(maybe::transpose OF integer AND string(Some(Success(5))).value_or(None)
        .value_or(0))
END FUNCTION main
```

**Results**

```text
6
7
4
9
some
true
5
```

---

Previous: [std/math](math.md) | Next: [std/result](result.md)
