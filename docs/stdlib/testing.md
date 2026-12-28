# std/testing

Assertion and test-harness helpers, written in Freya. Native
testing (`TEST "...":` blocks, `freya test`, and the builtin
`assert_eq`/`assert_ne`/`assert_true`/`assert_false`) is the
primary mechanism; see [Native testing](../advanced/testing.md).
This module is kept for programs already using the harness.

```text
IMPORT std::testing FROM std AS testing
```

## Assertions with labels

Each function fails with a runtime error carrying the label and the
expected and actual values when the check does not hold.

| Function | Semantics |
| --- | --- |
| `assert_eq_integer(actual: integer, expected: integer, label: string) RETURNS void` | Fails unless the integers are equal. |
| `assert_eq_string(actual: string, expected: string, label: string) RETURNS void` | Fails unless the strings are equal. |
| `assert_eq_boolean(actual: boolean, expected: boolean, label: string) RETURNS void` | Fails unless the booleans are equal. |
| `assert_true(condition: boolean, label: string) RETURNS void` | Fails unless the condition holds. Note the label parameter: this shadows nothing, because the builtin `assert_true` takes an optional message instead. |
| `assert_false(condition: boolean, label: string) RETURNS void` | Fails unless the condition does not hold. |

## Harness

`Harness` is a counting harness: `check` records a result and prints
only failures; `summary` prints the totals and returns the exit code
`main` should return (0 when everything passed). Construct with
`harness_new() RETURNS Harness`. Methods: `check(MUTABLE VARIABLE SELF,
label: string, condition: boolean) RETURNS void`, `check_eq_integer(MUTABLE
VARIABLE SELF, label: string, actual: integer, expected: integer) RETURNS
void`, `check_eq_string(MUTABLE VARIABLE SELF, label: string, actual:
string, expected: string) RETURNS void`, and `summary(SELF) RETURNS integer`. The
fields `passed` and `failed` are readable.

```freya run
IMPORT std::testing FROM std AS testing

PRIVATE FUNCTION main() RETURNS integer:
    testing::assert_eq_integer(42, 42, "answer")
    testing::assert_eq_string("freya", "freya", "name")
    MUTABLE VARIABLE harness: testing::Harness = testing::harness_new()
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
