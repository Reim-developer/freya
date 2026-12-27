# std/testing

Assertion and test-harness helpers, written in Freya. Native
testing (`test "...":` blocks, `freya test`, and the builtin
`assert_eq`/`assert_ne`/`assert_true`/`assert_false`) is the
primary mechanism; see [Native testing](../advanced/testing.md).
This module is kept for programs already using the harness.

```text
import std::testing from std as testing
```

## Assertions with labels

Each function fails with a runtime error carrying the label and the
expected and actual values when the check does not hold.

| Function | Semantics |
| --- | --- |
| `assert_eq_integer(actual: integer, expected: integer, label: string) returns void` | Fails unless the integers are equal. |
| `assert_eq_string(actual: string, expected: string, label: string) returns void` | Fails unless the strings are equal. |
| `assert_eq_boolean(actual: boolean, expected: boolean, label: string) returns void` | Fails unless the booleans are equal. |
| `assert_true(condition: boolean, label: string) returns void` | Fails unless the condition holds. Note the label parameter: this shadows nothing, because the builtin `assert_true` takes an optional message instead. |
| `assert_false(condition: boolean, label: string) returns void` | Fails unless the condition does not hold. |

## Harness

`Harness` is a counting harness: `check` records a result and prints
only failures; `summary` prints the totals and returns the exit code
`main` should return (0 when everything passed). Construct with
`harness_new() returns Harness`. Methods: `check(mutable variable self,
label: string, condition: boolean) returns void`, `check_eq_integer(mutable
variable self, label: string, actual: integer, expected: integer) returns
void`, `check_eq_string(mutable variable self, label: string, actual:
string, expected: string) returns void`, and `summary(self) returns integer`. The
fields `passed` and `failed` are readable.

```freya run
import std::testing from std as testing

private function main() returns integer:
    testing::assert_eq_integer(42, 42, "answer")
    testing::assert_eq_string("freya", "freya", "name")
    mutable variable harness: testing::Harness = testing::harness_new()
    harness.check("one is one", 1 == 1)
    harness.check_eq_integer("sum", 1 + 2, 3)
    harness.check_eq_string("join", "fre" + "ya", "freya")
    return harness.summary()
end
// output:
// 3 passed, 0 failed
```

---

Previous: [std/typing](typing.md) | Next: [Command line reference](../cli.md)
