# Values and control flow

## Numbers, booleans, and text

The everyday scalar types are `int` (signed 64-bit), `float`
(IEEE 754 binary64), `bool`, `char` (one Unicode scalar value), and
`string` (valid UTF-8). Sized types `i32`, `u32`, `u64`, and `f32`
exist for exact-width work; see
[Types](../reference/types.md#numeric-types).

```freya run
function main() -> void:
    var answer: int = 6 * 7
    var ratio: float = 1.0 / 4.0
    var ready: bool = answer > 40 and not false
    print(answer)
    print(ratio)
    print(ready)
    print(-2 ** 2)
    print(-7 div 2)
    print(-7 % 2)
end
// output:
// 42
// 0.25
// true
// -4
// -4
// -1
```

Integer arithmetic is checked: overflow, division by zero, and a
negative `int` exponent are runtime errors, never silent wraps.
`**` is exponentiation and binds tighter than a leading sign, so
`-2 ** 2` is `-(2 ** 2)`. `div` is floor division and `%` is the
truncating remainder. Bitwise operators `&`, `|`, `^`, `~`, `<<`,
and `>>` work on the 64-bit pattern of an `int`.

Conversions are explicit builtin calls and are range-checked:

```freya run
function main() -> void:
    print(int(2.9))
    print(float(3) / 2.0)
    print(int('a'))
    print(char(98))
end
// output:
// 2
// 1.5
// 97
// b
```

## Strings

Strings are immutable and count Unicode codepoints, not bytes.
`len` counts codepoints, indexing returns a `char`, and slicing
copies a substring. Byte access is explicit through `byte_len()`,
`bytes()`, and `byte_at(i)`.

```freya run
function main() -> void:
    var greeting: string = "hello"
    print(len(greeting))
    print(greeting[1])
    print(greeting[1..4])
    print("ab" * 3)
    print("ell" in greeting)
    print("  freya  ".trim().upper())
    print("{42:5}|{3.14159:.2}")
end
// output:
// 5
// e
// ell
// ababab
// true
// FREYA
//    42|3.14
```

Interpolation accepts an optional format spec: `{expr:width}` pads
with spaces on the left and `{expr:width.precision}` also fixes
decimal places for floats or caps the length of a string. `{{` is a
literal brace. Slice bounds are checked, never clamped: an
out-of-range slice is a runtime error.

## Arrays

An array type is written `T[]`. Array literals take their element
type from the annotation or from the first element; an empty array
needs the annotation. Arrays are shared references, but the
mutating methods require a `var` receiver and write the result
back to it, so aliases do not observe the mutation. That rule keeps
mutation visible at the assignment site.

```freya run
function main() -> void:
    mutable var words: string[] = ["pear", "apple", "fig"]
    print(words.sort().join(", "))
    words.push("kiwi")
    print(len(words))
    print(words.pop().unwrap_or("none"))
    print(words[0])
    print("fig" in words)
end
// output:
// apple, fig, pear
// 4
// kiwi
// apple
// true
```

`pop` returns an `Option`, because an empty array has nothing to
pop; `unwrap_or` supplies the fallback. [Errors and
testing](errors-and-testing.md) explains `Option` properly.

## Conditionals and loops

`if`/`elif`/`else`, `while`, and `for` are statements. Conditions
must be `bool`; there is no truthiness. The conditional expression
`cond ? a : b` picks one of two values of the same type and
evaluates only the chosen branch.

```freya run
function classify(n: int) -> string:
    if n < 0:
        return "negative"
    elif n == 0:
        return "zero"
    else:
        return n > 100 ? "big" : "positive"
    end
end

function main() -> void:
    print(classify(-1))
    print(classify(0))
    print(classify(7))
    mutable var countdown: int = 3
    while countdown > 0:
        print(countdown)
        countdown -= 1
    end
end
// output:
// negative
// zero
// positive
// 3
// 2
// 1
```

`for` iterates arrays, strings (one `char` per codepoint), ranges,
maps, sets, iterators, and user-defined iterators. The loop
variable is immutable and its type is annotated. `break` and
`continue` work as usual.

```freya run
function main() -> void:
    for word: string in ["one", "two"]:
        print(word)
    end
    for c: char in "ab":
        print(c)
    end
    for i: int in 0..3:
        if i == 1:
            continue
        end
        print(i)
    end
end
// output:
// one
// two
// a
// b
// 0
// 2
```

Compound assignment (`+=`, `<<=`, and the rest) and statement
`++`/`--` update a mutable target. They are statements, not
expressions, so they produce no value to misuse.

## Constants and aliases

A `const` names a literal value and a `type` declaration names
another type. Both are declarations, usable anywhere in the module:

```freya run
const LIMIT: int = 100
type Scores = int[]

function main() -> void:
    var scores: Scores = [10, 20, 30]
    print(min(LIMIT, scores.sum()))
end
// output:
// 60
```

Comments start with `#` and run to the end of the line. Statements
end at a newline; an expression may continue on the next line after
an operator, inside brackets, or before a `.method` in a chain.

---

Previous: [Getting started](getting-started.md) | Next: [Functions and closures](functions-and-closures.md)
