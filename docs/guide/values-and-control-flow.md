# Values and control flow

## Numbers, booleans, and text

The everyday scalar types are `integer` (signed 64-bit), `float`
(IEEE 754 binary64), `boolean`, `character` (one Unicode scalar value), and
`string` (valid UTF-8). Sized types `i32`, `u32`, `u64`, and `f32`
exist for exact-width work; see
[Types](../reference/types.md#numeric-types).

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE answer: integer = 6 * 7
    IMMUTABLE VALUE VARIABLE ratio: float = 1.0 / 4.0
    IMMUTABLE VALUE VARIABLE ready: boolean = answer GREATER THAN 40 AND NOT FALSE
    print(answer)
    print(ratio)
    print(ready)
    print(-2 ** 2)
    print(-7 DIV 2)
    print(-7 % 2)
END FUNCTION main
```

**Results**

```text
42
0.25
true
-4
-4
-1
```

Integer arithmetic is checked: overflow, division by zero, and a
negative `integer` exponent are runtime errors, never silent wraps.
`**` is exponentiation and binds tighter than a leading sign, so
`-2 ** 2` is `-(2 ** 2)`. `DIV` is floor division and `%` is the
truncating remainder. Bitwise operators `&`, `|`, `^`, `~`, `<<`,
and `>>` work on the 64-bit pattern of an `integer`.

Conversions are written with `AS` and are range-checked. `AS`
binds looser than additive, so `a + b AS float` converts the
sum, and tighter than comparison. A conversion between
unrelated types needs an `IMPLEMENT typing::Convert OF Target
FOR Source` block; there is no implicit conversion:

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(2.9 AS integer)
    print(3 AS float / 2.0)
    print('a' AS integer)
    print(98 AS character)
END FUNCTION main
```

**Results**

```text
2
1.5
97
b
```

## Strings

Strings are immutable and count Unicode codepoints, not bytes.
`len` counts codepoints, indexing returns a `character`, and slicing
copies a substring. Byte access is explicit through `byte_len()`,
`bytes()`, and `byte_at(i)`.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE greeting: string = "hello"
    print(len(greeting))
    print(greeting AT 1)
    print(greeting AT 1..4)
    print("ab" * 3)
    print("ell" IN greeting)
    print("  freya  ".trim().upper())
    print("{42:5}|{3.14159:.2}")
END FUNCTION main
```

**Results**

```text
5
e
ell
ababab
true
FREYA
   42|3.14
```

Interpolation accepts an optional format spec: `{expr:width}` pads
with spaces on the left and `{expr:width.precision}` also fixes
decimal places for floats or caps the length of a string. `{{` is a
literal brace. Slice bounds are checked, never clamped: an
out-of-range slice is a runtime error.

## Arrays

An array type is written `ARRAY OF T`. Array literals take their element
type from the annotation or from the first element; an empty array
needs the annotation. A bare array is a value: the mutating methods
write the result back to the receiver place, so no other binding
observes the mutation. A `SHARED ARRAY` aliases one shell, and every
alias observes each mutation, including growth and element
assignment. Conversion between the forms is explicit, through `AS`,
`clone()`, and `share()`.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    MUTABLE VALUE VARIABLE words: ARRAY OF string = ARRAY "pear", "apple", "fig" END
    print(words.sort().join(", "))
    words.push("kiwi")
    print(len(words))
    print(words.pop().value_or("none"))
    print(words AT 0)
    print("fig" IN words)
END FUNCTION main
```

**Results**

```text
apple, fig, pear
4
kiwi
apple
true
```

`pop` returns a `Maybe`, because an empty array has nothing to
pop; `value_or` supplies the fallback. [Errors and
testing](errors-and-testing.md) explains `Maybe` properly.

## Conditionals and loops

`IF`/`ELSE IF`/`ELSE`, `WHILE`, and `FOR` are statements. Conditions
must be `boolean`; there is no truthiness. The conditional expression
`CHOOSE a WHEN cond OTHERWISE b` picks one of two values of
the same type and evaluates only the chosen branch.

```freya run
PRIVATE FUNCTION classify(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE string:
    IF n LESS THAN 0:
        RETURN "negative"
    ELSE IF n EQUAL 0:
        RETURN "zero"
    ELSE:
        RETURN CHOOSE "big" WHEN n GREATER THAN 100 OTHERWISE "positive"
      END
END FUNCTION classify

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(classify(-1))
    print(classify(0))
    print(classify(7))
    MUTABLE VALUE VARIABLE countdown: integer = 3
    WHILE countdown GREATER THAN 0:
        print(countdown)
        BIND countdown - 1 TO countdown
      END
END FUNCTION main
```

**Results**

```text
negative
zero
positive
3
2
1
```

`FOR` iterates arrays, strings (one `character` per codepoint), ranges,
maps, sets, iterators, and user-defined iterators. The loop
variable is immutable and its type is annotated. `BREAK` and
`CONTINUE` work as usual.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    FOR IMMUTABLE VALUE word: string IN ARRAY "one", "two" END:
        print(word)
      END

    FOR IMMUTABLE VALUE c: character IN "ab":
        print(c)
      END

    FOR IMMUTABLE VALUE i: integer IN 0..3:
        IF i EQUAL 1:
            CONTINUE
          END

        print(i)
      END
END FUNCTION main
```

**Results**

```text
one
two
a
b
0
2
```

There are no compound assignment or increment operators.
Updating a mutable target is a `BIND` statement that states
the new value in full: `BIND count + 1 TO count`.

## Constants and aliases

A `CONSTANT` names a literal value and a `TYPE` declaration names
another type. Both are declarations, usable anywhere in the module:

```freya run
PRIVATE IMMUTABLE VALUE CONSTANT LIMIT: integer = 100

PRIVATE TYPE Scores = ARRAY OF integer

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE scores: Scores = ARRAY 10, 20, 30 END
    print(min(LIMIT, scores.sum()))
END FUNCTION main
```

**Results**

```text
60
```

A type alias is written `TYPE Name = Type` and names any type:
a scalar, an array, a tuple, a `Map` or `Set`, a structure or
class, or a function type such as `Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer`. It is
transparent, not a new type: a value of the alias type is a
value of the target type and the other way round, with no
conversion, and aliases may chain through other aliases. An
alias to a structure or class is constructed with `NEW Alias(...)`,
which constructs the aliased type. Like other declarations, an
alias is usable before its declaration in the module, and a
`PUBLIC TYPE` alias is reached from another module through its
bound module name, as in `lib::Meters`, or bound into
scope with `FROM lib IMPORT Meters`.

```freya run
PRIVATE TYPE Scores = ARRAY OF integer

PRIVATE TYPE IntegerFunction = Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer

PRIVATE TYPE Transform = IntegerFunction

PRIVATE STRUCTURE Point:
    PUBLIC MUTABLE VALUE FIELD x: integer
    PUBLIC MUTABLE VALUE FIELD y: integer
END STRUCTURE Point

PRIVATE TYPE Location = Point

PRIVATE FUNCTION apply(IMMUTABLE VALUE f: Transform, IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE integer:
    RETURN f(value)
END FUNCTION apply

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE raw: ARRAY OF integer = ARRAY 10, 20, 30 END
    IMMUTABLE VALUE VARIABLE scores: Scores = raw
    print(scores.sum())
    IMMUTABLE VALUE VARIABLE total: integer = 40
    IMMUTABLE VALUE VARIABLE add_total: IntegerFunction =
        ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x + total
    print(apply(add_total, 2))
    IMMUTABLE VALUE VARIABLE here: Location = NEW Location(3, 4)
    IMMUTABLE VALUE VARIABLE point: Point = here
    print(point.x + point.y)
END FUNCTION main
```

**Results**

```text
60
42
7
```

An alias takes no type parameters of its own: write the concrete
type it names, as in `TYPE IntegerScores = ARRAY OF integer`, not a generic
alias over an element type. An alias also cannot name itself,
directly or through other aliases or a container:

```freya compile-error
PRIVATE TYPE A = B

PRIVATE TYPE B = A

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE x: A = 1
    print(x)
END FUNCTION main
```

**Error**

```text
type alias 'A' is recursive
```

The runnable program `examples/type_aliases.frey` tours these
rules. The formal statement is in
[Types](../reference/types.md#type-aliases).

Comments start with `#` and run to the end of the line. Statements
end at a newline; an expression may continue on the next line after
an operator, inside brackets, or before a `.method` in a chain.

---

Previous: [Getting started](getting-started.md) | Next: [Functions and closures](functions-and-closures.md)
