# Native testing

Freya has native tests: `test` blocks in `.frey` files, run with
`freya test`. There is no harness to import and no `main` to write
for a test file.

```freya test
private function double(n: int) -> int:
	return n * 2
end

test "doubles":
	assert_eq(double(21), 42)
end

test "strings":
	assert_eq("fre" + "ya", "freya")
	assert_ne(1, 2)
	assert_true(3 > 2)
	assert_false(3 < 2)
end
// output-contains: 2 passed, 0 failed, 0 skipped
```

```sh
freya test                  # discover under the current directory
freya test tests/           # discover under a directory
freya test math_test.frey   # one explicit file, any name
freya test --filter doubles # substring of path::name
freya test --list           # list selected tests, run nothing
freya test --nocapture      # stream test stdout instead of capturing
freya test --no-jit         # run on the bytecode VM only
```

## Discovery and order

A directory argument is searched recursively for files whose name
ends in `_test.frey`. Hidden directories are skipped and symlinked
directories are not followed. An explicit `.frey` file argument is
tested whatever its name, so tests colocated with ordinary code in
`math.frey` run with `freya test math.frey`. With no path
arguments the current directory is searched.

Files run in sorted path order and tests in declaration order
within their file: the order is deterministic and never depends on
filesystem enumeration. Only the entry file's tests run; test
blocks in imported modules belong to those files and run when
those files are tested. `main` is never run by `freya test`, and
a test file does not need one.

## Test blocks

```text
test "name":
	...
end

test "name" skip:
	...
end
```

The name is a string literal: non-empty, without a newline, and
unique within its file (a duplicate is a type error in test mode).
`skip` marks a test that is reported as skipped and not run; its
body is still type-checked, so a skipped test cannot rot silently.

Test blocks are not part of the ordinary program. `freya run`,
`freya check`, and `freya disasm` ignore test, setup, and teardown
blocks entirely: they are not type-checked, not compiled, and
cannot affect execution, so a broken or failing test never breaks
the program. Helper functions are ordinary declarations and are
checked as usual. Conversely, `freya test` type-checks the whole
program plus the entry file's test blocks before running anything
in that file; a type error is reported with its location, counts
as a file error, and the remaining files still run.

`test`, `setup`, `teardown`, and `skip` are recognized only in
these positions; they remain ordinary identifiers everywhere else,
so `function test(n: int) -> int:` and `var skip: int = 1` keep
working.

A test body is a void block: bare `return` ends the test early,
returning a value is a type error, and `yield` is not allowed.
There are no parameters; parameterized cases are ordinary loops
or helper functions called from the test, which keeps the case
data explicit in the test.

## Assertions

Assertions are builtins, usable in any code, not only in tests:

| Assertion | Meaning |
|---|---|
| `assert(condition)` / `assert(condition, message)` | Fail when the condition is false. |
| `assert_eq(actual, expected)` / `assert_eq(actual, expected, message)` | Fail when the values differ, reporting both. |
| `assert_ne(actual, expected)` / `assert_ne(actual, expected, message)` | Fail when the values are equal. |
| `assert_true(condition)` / `assert_true(condition, message)` | Fail when the condition is false. |
| `assert_false(condition)` / `assert_false(condition, message)` | Fail when the condition is true. |

`assert_eq` and `assert_ne` compare structurally: scalars,
strings, chars, ranges, and arrays, tuples, enums, structs, maps,
and sets built from them. This is wider than `==`, which has no
array or struct form; the assertion is the explicit structural
comparison, and map and set comparison is order-insensitive like
collection `==`. Function values, iterators, `void`, and bare type
parameters have no structural equality and are type errors.
Comparison and display are depth-capped, so cyclic values
terminate instead of recursing forever; values past the cap
compare unequal and display as `...`.

A failure is a runtime error at the assertion's location, so an
assertion inside a helper function reports the helper's line:

```text
test math_test.frey::doubles ... FAILED
math_test.frey:9:2: error: assert_eq failed: expected 43, got 42
```

Values display as Freya literals: strings quoted and escaped,
arrays as `[1, 2]`, structs as `Point { x: 1, y: 2 }`, enums as
`Some(1)`, maps as `{"a": 1}`. Long values are truncated.

## Setup and teardown

A file may declare one `setup:` block and one `teardown:` block.
They run around every test in that file, in the same VM as the
test, so setup can seed the random generator or prepare files the
test observes:

```freya test
import std::random from std as random

setup:
	random::seed(42)
end

teardown:
	print("done")
end

test "seeded":
	assert_true(random::int(0, 1000000) >= 0)
end
// output-contains: 1 passed, 0 failed, 0 skipped
```

A setup failure skips the test body; teardown always runs, and a
teardown failure fails the test even when the body passed. There
are no globals in Freya, so setup cannot hand values to a test;
build fixtures with ordinary helper functions returning values.

## Isolation, output, and exit status

Every test runs in a fresh VM: no stack, RNG state, or failure
leaks between tests. A failing assertion, a runtime error, the
recursion limit, or `exit` with a nonzero code fails that one
test and the suite continues. `exit(0)` ends the current phase
(setup, body, or teardown) without failing it; the runner owns
the process, so no test can exit the suite.

Test stdout is captured per test and shown only when the test
fails, after its `FAILED` line and before the diagnostic.
`--nocapture` streams it live instead. Passing tests print one
line each:

```text
test math_test.frey::doubles ... ok
test math_test.frey::strings ... ok
test math_test.frey::later ... skipped

2 passed, 0 failed, 1 skipped
```

The summary counts passed, failed, and skipped tests, plus
filtered-out tests and file errors when either is nonzero. Exit
status is 0 only when every selected test passes. It is 1 on any
test failure, any file error, or an empty selection (no tests
found, or a filter matching nothing), so a misconfigured suite
cannot pass silently. It is 2 on a usage or discovery error:
unknown option, missing path, or a path that is neither a `.frey`
file nor a directory.

The standard library's own tests are the worked example:
`freya test tests/freya/std_test.frey` runs them, and
`examples/testing.frey` in the repository shows tests
colocated with a program.

---

Previous: [Command line reference](../cli.md) | Next: [Intermediate representation](ir.md)
