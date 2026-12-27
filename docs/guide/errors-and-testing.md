# Errors and testing

Freya has no null and no exceptions. Absence is `Option<T>`,
failure is `Result<T, E>`, and both are handled explicitly with
`match`, core methods, or an `otherwise` expression.

## Option and Result

```freya run
private function main() returns void:
    variable parsed: Result<integer, string> = "42".parse_integer()
    print(parsed.map(anonymous function (n: integer) returns integer => n + 1).value_or(0))
    print("nope".parse_integer().is_failure())
    variable maybe: Option<integer> = Some(41)
    print(maybe.map(anonymous function (n: integer) returns integer => n + 1).value_or(0))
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
characters, and overflow are `Failure` values, never runtime errors.
The core methods are `is_some`, `is_none`, `is_success`, `is_failure`,
`value_or`, `map`, and `and_then`; see
[Core methods](../stdlib/core-methods.md). There is no `unwrap` or
`expect`: the manual panic path is a match arm,
`case Failure(error) => panic(error)`.

## Propagation with otherwise

`expr otherwise error` takes the `Success` value of a `Result`. On
`Failure(error)` the enclosing function returns immediately with
that `Failure`; the error is carried through unchanged, with no
implicit conversion. The enclosing function must return
`Result<_, E>` with the same error type `E`, or the program does
not compile and the diagnostic names both error types. The
`Option` form is `expr otherwise absent`: it takes the `Some`
value, or returns `None` from an enclosing `Option`-returning
function.

```freya run
private function parse_positive(text: string) returns Result<integer, string>:
    variable value: integer = text.parse_integer() otherwise error
    if value <= 0:
        return Failure("not positive")
    end
    return Success(value)
end

private function main() returns void:
    print(parse_positive("42").value_or(-1))
    print(parse_positive("x").value_or(-1))
    print(parse_positive("-3").is_failure())
end
// output:
// 42
// -1
// true
```

An `otherwise` expression has the lowest expression precedence: it
ends a whole initializer, assignment, return, condition, or
statement, and using one inside a larger expression requires an
intermediate variable. As a statement, `handle() otherwise error`
discards the `Success` value explicitly. A `Result` value may not
be discarded silently: an expression statement or an unused
binding holding a `Result` is a compile error, so deferring one
means binding it and matching it later. In a `void`-returning
function, including `main`, `otherwise error` is an explicit panic
boundary: a `Failure(error)` becomes a runtime error carrying the
error value at that point, and `otherwise absent` on `None` is a
runtime error naming the absent value. `Success()` constructs the
void success of a `Result<void, E>`, and `Error` remains a free
type name for user-defined error types.

## Assertions

Assertions are builtins, usable in any code. `assert_eq` and
`assert_ne` compare structurally, wider than `==`: arrays, tuples,
enumerations, structures, maps, and sets built from scalars all compare, and
a failure reports both values.

```freya run
private function main() returns void:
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
private function clamp(value: integer, low: integer, high: integer) returns integer:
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
private function main() returns void:
    variable values: integer[] = [1, 2, 3]
    print(values[10])
end
// error: out of bounds
```

The full list of runtime error conditions is in
[Errors and diagnostics](../reference/errors.md).

---

Previous: [FFI and embedding](ffi-and-embedding.md) | Next: [Modules and the standard library](modules-and-stdlib.md)
