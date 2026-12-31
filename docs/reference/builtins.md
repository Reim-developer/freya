# Builtins

Builtins need no import and are called like functions. Named
arguments are not accepted for builtins; pass positionally.

## Output and length

| Builtin | Type | Semantics |
| --- | --- | --- |
| `print(value)` | `void` | One numeric, `boolean`, `character`, or `string` value, written followed by one LF byte. No newline translation happens on any platform: a string containing CRLF prints those exact bytes, and the line terminator is LF even on Windows. `boolean` prints as `true` or `false`; `float` prints with 15 significant digits, so `3.0` prints as `3`; `f32` prints with 9. |
| `len(value)` | `integer` | Codepoint count of a string, element count of an array, map, or set, or element count of a range (zero for an empty range, saturating at the maximum `integer`). |

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(3.0)
    print(TRUE)
    print(len("freya"))
    print(len(ARRAY 1, 2, 3 END))
    print(len(0..10))
END FUNCTION main
```

**Results**

```text
3
true
5
3
10
```

## Conversions

Conversion is the `AS` form, not a call: `x AS integer`,
`x AS i32`, `x AS u32`, `x AS u64`, `x AS float`, and
`x AS f32` accept any numeric `x`. Integer targets are
range-checked at runtime; float to integer truncates toward
zero. `c AS integer` is the codepoint of a `character`, and
`n AS character` builds a character from an `integer`, a
runtime error when `n` is not a Unicode scalar value. A
conversion between unrelated types is declared with
`IMPLEMENT typing::Convert OF Target FOR Source` and its
`convert` method; `x AS Target` then runs that method. The
implement may be generic (`GENERIC IMPLEMENT
typing::Convert OF T FOR Box OF T` converts `Box OF integer`
to `integer`), a parameter bounded by
`typing::Convert OF Target` converts to `Target`, and a
`SHARED DYNAMIC typing::Convert OF Target` value converts through
its vtable. One source type may implement Convert for several
targets; the written target selects the implement. A
same-type `AS` is an error: bind the value directly. The
trait-object conversion is also the `AS` form,
`value AS SHARED DYNAMIC Trait`; no context converts to a
trait object implicitly. See
[Types](types.md#numeric-types).

## Math

`abs`, `min`, and `max` take matching numeric values (`abs` takes
one) and return the same type. `sqrt`, `floor`, and `ceil` take one
`float` or `f32` and return the same type; `floor` and `ceil`
return integral floats, not integers. `pow` takes two matching
float values. `sqrt` of a negative value is a runtime error, and
`abs` of the minimum integer overflows like other checked
arithmetic. Integer power remains the `**` operator.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(abs(-7))
    print(min(3, 9))
    print(max(3.5, 9.5))
    print(sqrt(16.0))
    print(floor(2.7))
    print(ceil(2.1))
    print(pow(2.0, 10.0))
END FUNCTION main
```

**Results**

```text
7
3
9.5
4
2
3
1024
```

## Assertions

Assertions are builtins, usable in any code, not only in tests:

| Assertion | Meaning |
| --- | --- |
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
containers already being compared is assumed equal, so a cycle
compares against a cycle with the same contents. Only the failure
display is depth-capped and truncated, showing `...` past the cap.

A failure is a runtime error at the assertion's location, so an
assertion inside a helper function reports the helper's line.
Values display as Freya literals: strings quoted and escaped,
arrays as `ARRAY 1, 2 END`, structures as `NEW Point(x: 1, y: 2)`, enumerations as
`Some(1)`, maps as `{"a": 1}`. Long values are truncated.

```freya runtime-error
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    assert_eq(42, 43)
END FUNCTION main
```

**Error**

```text
assert_eq failed: expected 43, got 42
```

## Process and concurrency

These four builtins are plain names, like `print`: no import
and no qualifier. They are the complete list; every other
native operation is reached through an imported standard
library module by its bound module name, `alias::name(...)` or
`std::strings::name(...)` (see [Modules](modules.md)).
Scheduling and driving asynchronous tasks are explicit imports,
`spawn_task`, `block_on_task`, `detach_task`, `detach_group`,
and `TaskGroup` from `std::asynchronous`
(see [Asynchronous and await](../guide/asynchronous.md)).

| Builtin | Type | Semantics |
| --- | --- | --- |
| `args()` | `ARRAY OF string` | The program arguments after the script name. |
| `env(name)` | `Maybe OF string` | The environment variable `name`, or `None` when unset. |
| `exit(code)` | diverges | Ends the process with `code` after flushing output. |
| `thread_spawn(closure)` | `JoinHandle OF T` | Runs a `Function() RETURNS IMMUTABLE VALUE T` closure on a new thread with deep-copied captures. A literal closure capturing a `MUTABLE VALUE VARIABLE` is an error; capture a snapshot or use a channel. |

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(env("FREYA_BUILTINS_EXAMPLE_UNSET").is_none())
    print(len(args()))
END FUNCTION main
```

**Results**

```text
true
0
```

---

Previous: [Errors and diagnostics](errors.md) | Next: [Standard library overview](../stdlib/index.md)
