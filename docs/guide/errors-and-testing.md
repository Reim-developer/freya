# Errors and testing

Freya has no null and no exceptions. Absence is `Option<T>`,
failure is `Result<T, E>`, and both are handled explicitly with
`match`, core methods, or the propagation operator `?`.

## Option and Result

```freya run
private function main() -> void:
    variable parsed: Result<integer, string> = "42".parse_integer()
    print(parsed.map(anonymous function (n: integer) -> integer => n + 1).unwrap_or(0))
    print("nope".parse_integer().is_err())
    variable maybe: Option<integer> = Some(41)
    print(maybe.map(anonymous function (n: integer) -> integer => n + 1).unwrap_or(0))
    variable missing: Option<integer> = None
    print(missing.is_none())
end
// output:
// 43
// true
// 42
// true
```

Parsing is strict and whole-string: surrounding spaces, trailing
characters, and overflow are `Err` values, never runtime errors.
The core methods are `is_some`, `is_none`, `is_ok`, `is_err`,
`unwrap_or`, `expect`, `map`, and `and_then`; see
[Core methods](../stdlib/core-methods.md). `expect(message)` is
the explicit assertion form: it returns the value or fails at
runtime carrying the message.

## Propagation with ?

Postfix `expr?` unwraps an `Option` or `Result`. On `None` or
`Err(error)` the enclosing function returns immediately with that
value; the error is carried through unchanged, with no implicit
conversion. The enclosing function must return a matching `Option`
or `Result` type.

```freya run
private function parse_positive(text: string) -> Result<integer, string>:
    variable value: integer = text.parse_integer()?
    if value <= 0:
        return Err("not positive")
    end
    return Ok(value)
end

private function main() -> void:
    print(parse_positive("42").unwrap_or(-1))
    print(parse_positive("x").unwrap_or(-1))
    print(parse_positive("-3").is_err())
end
// output:
// 42
// -1
// true
```

`?` is written adjacent to its operand (`f()?`); the conditional
keeps whitespace before its `?` (`cond ? a : b`). Adjacency is what
distinguishes the two.

## Assertions

Assertions are builtins, usable in any code. `assert_eq` and
`assert_ne` compare structurally, wider than `==`: arrays, tuples,
enums, structs, maps, and sets built from scalars all compare, and
a failure reports both values.

```freya run
private function main() -> void:
    assert_eq([1, 2], [1, 2])
    assert_ne("freya", "other")
    assert_true(3 > 2)
    assert_false(3 < 2)
    print("all assertions passed")
end
// output:
// all assertions passed
```

## Native tests

Tests live next to the code they test, in `test "...":` blocks run
by `freya test`. There is no harness to import and no `main` to
write for a test file.

```freya test
private function clamp(value: integer, low: integer, high: integer) -> integer:
    if value < low:
        return low
    end
    if value > high:
        return high
    end
    return value
end

test "clamp inside range":
    assert_eq(clamp(5, 0, 10), 5)
end

test "clamp above range":
    assert_eq(clamp(42, 0, 10), 10)
    assert_ne(clamp(42, 0, 10), 42)
end

test "not yet" skip:
    assert_eq(clamp(1, 0, 10), 2)
end
// output-contains: 2 passed, 0 failed, 1 skipped
```

```sh
freya test                  # declared freya_test targets in a
                            # project, else discover *_test.frey
freya test math_test.frey   # one explicit file, any name
freya test --filter clamp   # substring of path::name
freya test --list           # list selected tests, run nothing
```

Test blocks are ignored entirely by `freya run`, `check`, and
`disasm`: they are not type-checked there, so a broken test never
breaks the program. Under `freya test` the whole program plus the
entry file's test blocks are checked before anything runs. A
skipped test is still type-checked, so it cannot rot silently.
Setup and teardown blocks, discovery rules, output capture, and
exit status are specified in
[Native testing](../advanced/testing.md).

## Runtime errors

Checked arithmetic, bounds checks, and the call-depth limit make
runtime errors explicit and located instead of crashes:

```freya runtime-error
private function main() -> void:
    variable values: integer[] = [1, 2, 3]
    print(values[10])
end
// error: out of bounds
```

The full list of runtime error conditions is in
[Errors and diagnostics](../reference/errors.md).

---

Previous: [FFI and embedding](ffi-and-embedding.md) | Next: [Modules and the standard library](modules-and-stdlib.md)
