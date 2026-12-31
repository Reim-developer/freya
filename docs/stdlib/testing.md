# std/testing

Assertion and test-harness helpers, written in Freya. Native
testing (`TEST "...":` blocks, `freya test`, and the builtin
`assert_eq`/`assert_ne`/`assert_true`/`assert_false`) is the
primary mechanism; see [Native testing](../advanced/testing.md).
This module is kept for programs already using the harness.

```text
FROM std IMPORT testing
```

## Assertions with labels

Each function fails with a runtime error carrying the label and the
expected and actual values when the check does not hold.

| Function | Semantics |
| --- | --- |
| `assert_eq_integer(IMMUTABLE VALUE actual: integer, IMMUTABLE VALUE expected: integer, IMMUTABLE VALUE label: string) RETURNS IMMUTABLE VALUE void` | Fails unless the integers are equal. |
| `assert_eq_string(IMMUTABLE VALUE actual: string, IMMUTABLE VALUE expected: string, IMMUTABLE VALUE label: string) RETURNS IMMUTABLE VALUE void` | Fails unless the strings are equal. |
| `assert_eq_boolean(IMMUTABLE VALUE actual: boolean, IMMUTABLE VALUE expected: boolean, IMMUTABLE VALUE label: string) RETURNS IMMUTABLE VALUE void` | Fails unless the booleans are equal. |
| `assert_true(IMMUTABLE VALUE condition: boolean, IMMUTABLE VALUE label: string) RETURNS IMMUTABLE VALUE void` | Fails unless the condition holds. Note the label parameter: this shadows nothing, because the builtin `assert_true` takes an optional message instead. |
| `assert_false(IMMUTABLE VALUE condition: boolean, IMMUTABLE VALUE label: string) RETURNS IMMUTABLE VALUE void` | Fails unless the condition does not hold. |

## Harness

`Harness` is a counting harness: `check` records a result and prints
only failures; `summary` prints the totals and returns the exit code
`main` should return (0 when everything passed). Construct with
`harness_new() RETURNS IMMUTABLE VALUE Harness`. Methods: `check(MUTABLE VALUE SELF, IMMUTABLE VALUE label: string, IMMUTABLE VALUE condition: boolean) RETURNS IMMUTABLE VALUE void`, `check_eq_integer(MUTABLE VALUE SELF, IMMUTABLE VALUE label: string, IMMUTABLE VALUE actual: integer, IMMUTABLE VALUE expected: integer) RETURNS IMMUTABLE VALUE void`, `check_eq_string(MUTABLE VALUE SELF, IMMUTABLE VALUE label: string, IMMUTABLE VALUE actual: string, IMMUTABLE VALUE expected: string) RETURNS IMMUTABLE VALUE void`, and `summary(IMMUTABLE VALUE SELF) RETURNS IMMUTABLE VALUE integer`. The
fields `passed` and `failed` are readable.

```freya run
FROM std IMPORT testing

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE integer:
    testing::assert_eq_integer(42, 42, "answer")
    testing::assert_eq_string("freya", "freya", "name")

    MUTABLE VALUE VARIABLE harness: testing::Harness = testing::harness_new()

    harness.check("one is one", 1 EQUAL 1)
    harness.check_eq_integer("sum", 1 + 2, 3)
    harness.check_eq_string("join", "fre" + "ya", "freya")

    RETURN harness.summary()
END FUNCTION main
```

**Results**

```text
3 passed, 0 failed
```

---

Previous: [std/typing](typing.md) | Next: [Command line reference](../cli.md)
