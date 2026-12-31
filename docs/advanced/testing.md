# Native testing

Freya has native tests: `TEST` blocks in `.frey` files, run with
`freya test`. There is no harness to import and no `main` to write
for a test file.

```freya test
PRIVATE FUNCTION double(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:
	RETURN n * 2
END FUNCTION double

TEST "doubles":
	assert_eq(double(21), 42)
END

TEST "strings":
	assert_eq("fre" + "ya", "freya")
	assert_ne(1, 2)
	assert_true(3 GREATER THAN 2)
	assert_false(3 LESS THAN 2)
END
```

**Results**

```text
2 passed, 0 failed, 0 skipped
```

```sh
freya test                  # declared targets in a project,
                            # else discover under this directory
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
`math.frey` run with `freya test math.frey`.

## Declared test targets

In a project, tests are declared like every other target.
`build.frey` names each test module with `b.freya_test`:

```freya check
FROM std IMPORT build

PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:
	IMMUTABLE VALUE VARIABLE tests: build::Target =
		b.freya_test("app-tests", entry: "tests/app_test.frey")

	RETURN b.graph(ARRAY tests END)
END FUNCTION targets
```

`freya test` with no path arguments in a directory holding a
`build.frey` runs exactly the declared `freya_test` entries, in
sorted path order, with the same per-test reporting, `--filter`,
`--list`, and `--nocapture` as discovery. The declaration is the
suite: a `*_test.frey` file in the project that no test target
declares is a diagnostic naming the file and the declaration to
add, and nothing runs, so the suite is never a silent subset.
The project scan skips hidden directories and the root `build/`
output, which is not project source; packages resolve through
the FreyaPackages store, never a `vendor/` directory.
A declared entry that does not exist is a diagnostic naming the
target and counts as a file error while the rest of the suite
still runs. A project whose `build.frey` declares no test target
says so and names the declaration to add, instead of discovering
whatever the filesystem holds. Explicit file and directory
arguments keep discovering, in a project or not, so one module
runs with `freya test tests/app_test.frey` and a scratch suite
needs no project at all. With no path arguments and no
`build.frey`, the current directory is searched.

A test target builds no artifact. `freya build` checks its entry
with its test blocks during analysis, so a broken test fails the
build instead of rotting, and then builds the binary, library,
and custom targets as declared. Selecting a test target to build
(`freya build app-tests`) is a diagnostic naming `freya test`,
and a binary or library may not depend on a test target, because
there is no artifact to depend on; a test target may depend on
the library it tests. `freya new` scaffolds the shape: a
`tests/<name>_test.frey` module and its `freya_test` declaration,
so `freya test` runs in a new project from the first minute.

Files run in sorted path order and tests in declaration order
within their file: the order is deterministic and never depends on
filesystem enumeration. Only the entry file's tests run; test
blocks in imported modules belong to those files and run when
those files are tested. `main` is never run by `freya test`, and
a test file does not need one.

## Test blocks

```freya test
TEST "addition":
	assert_eq(1 + 2, 3)
END

TEST "skipped example" skip:
	assert_eq(1 + 2, 3)
END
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

`TEST`, `SETUP`, `TEARDOWN`, and `skip` are recognized only in these
positions; they remain ordinary identifiers everywhere else, so
`FUNCTION TEST(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:` and `IMMUTABLE VALUE VARIABLE skip: integer = 1`
keep working.

A test body is a void block: bare `RETURN` ends the test early,
returning a value is a type error, and `YIELD` is not allowed.
There are no parameters; parameterized cases are ordinary loops
or helper functions called from the test, which keeps the case
data explicit in the test.

## Assertions

Three assertion vocabularies exist; each has one job, and
new code picks by where the check lives:

| Where | Vocabulary |
|---|---|
| Inside a program or a native `TEST` block | The builtin `assert` / `assert_eq` family below |
| An external suite driving a program (spawning it, staging files, comparing output) | Hippo `Context` checks (`check`, `eq_integer`, `eq_string`, ...); see [Hippo](../guide/hippo.md) |
| A program already using the `std::testing` harness | `std::testing`, kept for compatibility; new code does not start there |

Assertions are builtins, usable in any code, not only in tests:

| Assertion | Meaning |
|---|---|
| `assert(condition)` / `assert(condition, message)` | Fail when the condition is false. |
| `assert_eq(actual, expected)` / `assert_eq(actual, expected, message)` | Fail when the values differ, reporting both. |
| `assert_ne(actual, expected)` / `assert_ne(actual, expected, message)` | Fail when the values are equal. |
| `assert_true(condition)` / `assert_true(condition, message)` | Fail when the condition is false. |
| `assert_false(condition)` / `assert_false(condition, message)` | Fail when the condition is true. |

`assert_eq` and `assert_ne` compare structurally: scalars,
strings, characters, ranges, and arrays, tuples, enumerations, structures, maps,
and sets built from them. This is wider than `EQUAL`, which has no
array or structure form; the assertion is the explicit structural
comparison, and map and set comparison is order-insensitive like
collection `EQUAL`. Function values, iterators, `void`, and bare type
parameters have no structural equality and are type errors.
Comparison has no depth cap: values nested however deep compare
by their contents, and cyclic values terminate because a pair of
containers already being compared is assumed equal. Only the
failure display is depth-capped and truncated, showing `...`
past the cap.

A failure is a runtime error at the assertion's location, so an
assertion inside a helper function reports the helper's line:

```text
test math_test.frey::doubles ... FAILED
math_test.frey:9:2: error: assert_eq failed: expected 43, got 42
```

Values display as Freya literals: strings quoted and escaped,
arrays as `ARRAY 1, 2 END`, structures as `NEW Point(x: 1, y: 2)`, enumerations as
`Some(1)`, maps as `{"a": 1}`. Long values are truncated.

## Example tests

A structured `COMMENT` block before a declaration or a member
declaration may carry an `EXAMPLE` section and an `OUTPUT`
section; see [Lexical structure](../reference/lexical.md). The
example is then an example test: `freya test` executes it as a
test named for its declaration, for example `example for add`
or `example for Point.x`, and compares its stdout exactly
with the `OUTPUT` text, each line terminated by a newline,
blank lines included. The long form `OUTPUT WITHOUT TRAILING
NEWLINE`, closed by `END OUTPUT WITHOUT TRAILING NEWLINE`,
compares exactly with no final newline. A mismatch fails the
test and shows the expected and actual stdout. An example
without an `OUTPUT` section is type-checked on every build
and never executed, and an ordinary run never executes an
example.

## Setup and teardown

A file may declare one `SETUP:` block and one `TEARDOWN:` block.
They run around every test in that file, in the same VM as the
test, so setup can seed the random generator or prepare files the
test observes:

```freya test
FROM std IMPORT random

SETUP:
	random::seed(42)
END

TEARDOWN:
	print("done")
END

TEST "seeded":
	assert_true(random::integer(0, 1000000) GREATER THAN OR EQUAL 0)
END
```

**Results**

```text
1 passed, 0 failed, 0 skipped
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
test failure, any file error, an empty selection (no tests
found, or a filter matching nothing), an undeclared test file
in a project, or a project declaring no test target, so a
misconfigured suite cannot pass silently. It is 2 on a usage or discovery error:
unknown option, missing path, or a path that is neither a `.frey`
file nor a directory.

The standard library's own tests are the worked example. The
suite is one native test file per std module under
`tests/freya/`, declared as `freya_test` targets in
`tests/freya/build.frey`: `freya test tests/freya` runs all of
them by discovery, `freya test` inside `tests/freya` runs the
declared targets, and one module runs alone with
`freya test tests/freya/math_test.frey` or
`freya test --filter math_test tests/freya`. The test suite
pins its own total, so moving a test between files cannot
drop one silently. `examples/testing.frey` in the repository shows
tests colocated with a program.

| std module | Native test file | Tests |
| --- | --- | --- |
| `std/collections` | `collections_test.frey` | 13 |
| `std/strings` | `strings_test.frey` | 16 |
| `std/path` | `path_test.frey` | 13 |
| `std/iter` | `iter_test.frey` | 11 |
| `std/math` | `math_test.frey` | 10 |
| `std/json` | `json_test.frey` | 8 |
| `std/maybe` | `maybe_test.frey` | 5 |
| `std/result` | `result_test.frey` | 4 |
| `std/random` | `random_test.frey` | 4 |
| `std/reflect` | `reflect_test.frey` | 5 |
| `std/time` | `time_test.frey` | 3 |
| `std/fs` | `fs_test.frey` | 5 |
| `std/https` | `https_test.frey` | 2 |
| `std/asynchronous` | `asynchronous_test.frey` | 1 |
| `std/crypto` | `crypto_test.frey` | 1 |
| `std/env`, `std/process` | `env_process_test.frey` | 8 |
| `std/ffi` | `ffi_test.frey` | 1 |
| `std/tcp` | `tcp_test.frey` | 2 |
| `std/tls` | `tls_test.frey` | 1 |

The remaining std modules have no native test file, each for a
stated reason: `std/build` and `std/deps` are declaration
surfaces exercised by the build and package end-to-end tests
(and by this suite's own `build.frey`), the internal build-executor
modules under `std/` (not importable from user code) are
the native executor those builds run, `std/io` reads stdin and
is covered by end-to-end tests that feed it lines, and
`std/testing` is the legacy harness the native runner replaces,
covered by the runner's own tests.

---

Previous: [Command line reference](../cli.md) | Next: [Intermediate representation](ir.md)
