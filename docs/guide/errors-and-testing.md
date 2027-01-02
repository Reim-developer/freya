# Errors and testing

Freya has no null and no exceptions. Absence is `Maybe OF T`,
failure is `Result OF T AND E`, and both are handled explicitly with
`MATCH`, core methods, or an `OTHERWISE` expression.

## Maybe and Result

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	IMMUTABLE VALUE VARIABLE parsed: Result OF integer AND string = "42".parse_integer()

	print(parsed
		.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer THEN n +
		1).value_or(0))
	print("nope".parse_integer().is_failure())

	IMMUTABLE VALUE VARIABLE maybe: Maybe OF integer = Some(41)

	print(maybe
		.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer THEN n +
		1).value_or(0))

	IMMUTABLE VALUE VARIABLE missing: Maybe OF integer = None

	print(missing.is_none())
END FUNCTION main
```

**Results**

```text
43
true
42
true
```

Parsing is strict and whole-string: surrounding spaces, trailing
characters, and overflow are `Failure` values, never runtime errors.
The core methods are `is_some`, `is_none`, `is_success`, `is_failure`,
`value_or`, `map`, and `and_then`; see
[Core methods](../stdlib/core-methods.md). There is no `unwrap` or
`expect`: the manual panic path is a match arm,
`CASE Failure(IMMUTABLE VALUE error) THEN panic(error)`.

## Propagation with otherwise

`expr OTHERWISE ERROR` takes the `Success` value of a `Result`;
on `Failure(error)` the enclosing function returns that
`Failure` unchanged. The `Maybe` form is
`expr OTHERWISE ABSENT`.

```freya run
PRIVATE FUNCTION parse_positive(IMMUTABLE VALUE text: string) RETURNS IMMUTABLE VALUE Result OF integer AND
	string:
	IMMUTABLE VALUE VARIABLE value: integer = text.parse_integer() OTHERWISE ERROR

	IF value LESS THAN OR EQUAL 0:
		RETURN Failure("not positive")
	END

	RETURN Success(value)
END FUNCTION parse_positive

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	print(parse_positive("42").value_or(-1))
	print(parse_positive("x").value_or(-1))
	print(parse_positive("-3").is_failure())
END FUNCTION main
```

**Results**

```text
42
-1
true
```

A `Result` value may not be discarded silently. The precedence,
must-use, and panic-boundary rules are in
[Expressions](../reference/expressions.md#propagation).

## Assertions

Assertions are builtins, usable in any code; see
[Builtins](../reference/builtins.md#assertions).

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	assert_eq(ARRAY 1, 2 END, ARRAY 1, 2 END)
	assert_ne("freya", "other")
	assert_true(3 GREATER THAN 2)
	assert_false(3 LESS THAN 2)
	print("all assertions passed")
END FUNCTION main
```

**Results**

```text
all assertions passed
```

## Native tests

Tests live next to the code they test, in `TEST "...":` blocks run
by `freya test`. There is no harness to import and no `main` to
write for a test file.

```freya test
PRIVATE FUNCTION clamp(IMMUTABLE VALUE value: integer, IMMUTABLE VALUE low: integer,
	IMMUTABLE VALUE high: integer) RETURNS IMMUTABLE VALUE integer:
	IF value LESS THAN low:
		RETURN low
	END

	IF value GREATER THAN high:
		RETURN high
	END

	RETURN value
END FUNCTION clamp

TEST "clamp inside range":
	assert_eq(clamp(5, 0, 10), 5)
END

TEST "clamp above range":
	assert_eq(clamp(42, 0, 10), 10)
	assert_ne(clamp(42, 0, 10), 42)
END

TEST "not yet" skip:
	assert_eq(clamp(1, 0, 10), 2)
END
```

**Results**

```text
2 passed, 0 failed, 1 skipped
```

```sh
freya test                  # declared freya_test targets in a
                            # project, else discover *_test.frey
freya test math_test.frey   # one explicit file, any name
freya test --filter clamp   # substring of path::name
freya test --list           # list selected tests, run nothing
```

Discovery, setup and teardown, output capture, and exit status
are specified in [Native testing](../advanced/testing.md).

## Runtime errors

Runtime errors carry a source location and exit with status 1:

```freya runtime-error
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	IMMUTABLE VALUE VARIABLE values: ARRAY OF integer = ARRAY 1, 2, 3 END

	print(values AT 10)
END FUNCTION main
```

**Error**

```text
out of bounds
```

The full list of runtime error conditions is in
[Errors and diagnostics](../reference/errors.md).

---

Previous: [FFI and embedding](ffi-and-embedding.md) | Next: [Modules and the standard library](modules-and-stdlib.md)
