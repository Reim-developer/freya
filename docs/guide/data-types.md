# Structures, enumerations, and pattern matching

## Structures and methods

A `STRUCTURE` groups named fields. Construction is written with
`NEW`, positional arguments in field declaration order or named
arguments by field name, and sets every field exactly once.
Structures copy by value on assignment, argument passing, and
return; bare arrays, maps, and sets are value containers, and
their `SHARED` forms alias. Strings are immutable values.

```freya run
PRIVATE STRUCTURE Point:
    PUBLIC MUTABLE VALUE FIELD x: integer
    PUBLIC MUTABLE VALUE FIELD y: integer
END STRUCTURE Point

PRIVATE FUNCTION manhattan(IMMUTABLE VALUE p: Point) RETURNS IMMUTABLE VALUE integer:
    RETURN p.x + p.y
END FUNCTION manhattan

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE points: ARRAY OF Point = ARRAY NEW Point(1, 2), NEW Point(3, 4) END
    MUTABLE VALUE VARIABLE total: integer = 0

    FOR IMMUTABLE VALUE p: Point IN points:
        BIND total + manhattan(p) TO total
    END

    print(total)
END FUNCTION main
```

**Results**

```text
10
```

Methods live in `IMPLEMENT` blocks. The first parameter is `SELF`; a `MUTABLE VALUE SELF` method writes its mutated copy back to the receiver
place when it returns, so it must be called on a mutable place: a mutable variable, or a mutable field, array element, or map entry of one, as in `holder.counter.advance()`.

```freya run
PRIVATE STRUCTURE Counter:
    PUBLIC MUTABLE VALUE FIELD current: integer
    PUBLIC MUTABLE VALUE FIELD limit: integer
END STRUCTURE Counter

IMPLEMENT Counter:
    PUBLIC FUNCTION advance(MUTABLE VALUE SELF: Counter) RETURNS IMMUTABLE VALUE integer:
        IMMUTABLE VALUE VARIABLE value: integer = SELF.current

        BIND SELF.current + 1 TO SELF.current

        RETURN value
    END FUNCTION advance

    PUBLIC FUNCTION remaining(IMMUTABLE VALUE SELF: Counter) RETURNS IMMUTABLE VALUE integer:
        RETURN SELF.limit - SELF.current
    END FUNCTION remaining
END IMPLEMENT Counter

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    MUTABLE VALUE VARIABLE counter: Counter = NEW Counter(current: 0, limit: 3)

    print(counter.advance())
    print(counter.advance())
    print(counter.remaining())
END FUNCTION main
```

**Results**

```text
0
1
1
```

## Classes

A `CLASS` is constructed with `NEW` as well. Named arguments to
an explicit constructor bind its parameters in any order. A
parameter whose name matches a field assigns nothing by itself:
the constructor body initializes every field with an explicit
`BIND ... TO SELF.field`, unless the field declares an
initializer after its type. A class with no constructor is
constructed from its fields by name, exactly like a structure.

```freya run
PRIVATE CLASS Account:
    PRIVATE MUTABLE VALUE FIELD owner: string
    PRIVATE MUTABLE VALUE FIELD balance: integer

    PUBLIC CONSTRUCTOR(IMMUTABLE VALUE owner: string, IMMUTABLE VALUE opening: integer):
        BIND owner TO SELF.owner
        BIND opening TO SELF.balance
    END CONSTRUCTOR

    PUBLIC FUNCTION describe(IMMUTABLE VALUE SELF: Account) RETURNS IMMUTABLE VALUE string:

        RETURN "{SELF.owner}: {SELF.balance}"
    END FUNCTION describe
END CLASS Account

PRIVATE CLASS Duo:
    PUBLIC MUTABLE VALUE FIELD first: integer
    PUBLIC MUTABLE VALUE FIELD second: integer
END CLASS Duo

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE account: Account = NEW Account(opening: 7, owner: "ada")
    IMMUTABLE VALUE VARIABLE duo: Duo = NEW Duo(second: 2, first: 1)

    print(account.describe())
    print(duo.first + duo.second)
END FUNCTION main
```

**Results**

```text
ada: 7
3
```

## Tuples

A tuple type `(integer, string)` groups values without naming fields.
Elements are read by numeric index, and destructuring binds every
element at once. A one-element tuple is written `(integer,)`; there is
no zero-element tuple, because `void` is that type.

```freya run
PRIVATE FUNCTION divmod(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE (integer, integer):
    RETURN (a / b, a % b)
END FUNCTION divmod

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE pair: (integer, string) = (42, "freya")

    print(pair.0)
    print(pair.1)

    VARIABLE (IMMUTABLE VALUE q: integer, IMMUTABLE VALUE r: integer) = divmod(17, 5)

    print(q)
    print(r)
END FUNCTION main
```

**Results**

```text
42
freya
3
2
```

## Enumerations and Maybe

An `ENUMERATION` variant carries zero or one payload value, constructed
with the qualified name. `Maybe OF T` and `Result OF T AND E` are builtin
enumerations for absence and failure; there is no null.

```freya run
PRIVATE ENUMERATION Shape:
    Circle(float)
    Point
END ENUMERATION Shape

PRIVATE FUNCTION area(IMMUTABLE VALUE shape: Shape) RETURNS IMMUTABLE VALUE float:
    RETURN MATCH shape { CASE Circle(IMMUTABLE VALUE radius) THEN radius * radius, CASE Point THEN 0.0 }
END FUNCTION area

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(area(Shape::Circle(2.0)))
    print(area(Shape::Point))

    IMMUTABLE VALUE VARIABLE maybe: Maybe OF integer = Some(41)

    print(maybe.value_or(0) + 1)
END FUNCTION main
```

**Results**

```text
4
0
42
```

## Match

`MATCH` is an expression with `THEN` arms and a statement with
colon/`END` arms. Patterns nest, bind names, test literals and
ranges, destructure tuples and structures, and take guards. Matching
is exhaustive: a match that does not cover every value is a type
error naming a witness pattern, and an arm that can never match is
an unreachable-arm error.

```freya run
PRIVATE STRUCTURE Point:
    PUBLIC MUTABLE VALUE FIELD x: integer
    PUBLIC MUTABLE VALUE FIELD y: integer
END STRUCTURE Point

PRIVATE FUNCTION classify(IMMUTABLE VALUE value: Maybe OF (Maybe OF integer)) RETURNS IMMUTABLE VALUE string:
    RETURN MATCH value {
        CASE Some(Some(0)) THEN "zero",
        CASE Some(Some(IMMUTABLE VALUE n)) IF n GREATER THAN 10 THEN "big",
        CASE Some(Some(IMMUTABLE VALUE n)) THEN "small",
        CASE Some(None) THEN "inner none",
        CASE None THEN "none"
    }
END FUNCTION classify

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(classify(Some(Some(0))))
    print(classify(Some(Some(20))))
    print(classify(None))

    IMMUTABLE VALUE VARIABLE point: Point = NEW Point(x: 0, y: 7)

    print(MATCH point { CASE Point { x: 0, y: IMMUTABLE VALUE y } THEN y, CASE Point { x: IMMUTABLE VALUE x, .. } THEN x })
    print(MATCH 5 { CASE 0 THEN "zero", CASE 1..5 THEN "low", CASE 5..=10 THEN "mid", CASE _ THEN "high" })
END FUNCTION main
```

**Results**

```text
zero
big
none
7
mid
```

A guarded arm contributes no coverage to exhaustiveness, because
the guard may be false. Bindings are immutable, and `_` matches
anything without binding.

Forgetting a case is caught before the program runs:

```freya compile-error
PRIVATE FUNCTION describe(IMMUTABLE VALUE value: Maybe OF integer) RETURNS IMMUTABLE VALUE string:
    RETURN MATCH value { CASE Some(IMMUTABLE VALUE n) THEN "some" }
END FUNCTION describe
```

**Error**

```text
not exhaustive
```

## Maps and sets

`Map OF K TO V` and `Set OF T` are builtin hash collections with literal
syntax and insertion-order iteration. Bare maps and sets are values:
`insert` and `add` write the updated spine back to the receiver
place, and no other binding observes the change. The `SHARED Map`
and `SHARED Set` forms alias one shell, and every alias observes
each mutation.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE scores: Map OF string TO integer = Map OF string TO integer { "b": 2, "a": 1 }

    print(len(scores))

    FOR IMMUTABLE VALUE entry: (string, integer) IN scores:
        print(entry.0)
    END

    IMMUTABLE VALUE VARIABLE seen: Set OF integer = Set OF integer { 1, 2, 3 }

    print(2 IN seen)
    print(scores.get("b").value_or(0) + 1)
    print(scores.get("missing").is_none())
END FUNCTION main
```

**Results**

```text
2
b
a
true
3
true
```

Indexing a map with an absent key is a runtime error; `get` is the
explicit optional form, and `get_or(key, default)` returns the
stored value or the default. Key types must be hashable: scalars,
strings, characters, ranges, tuples of hashable types, and enumerations with
hashable payloads, including a recursive enumeration whose payloads
are hashable. `float` keys are a type error, because NaN
cannot be a key. A key nested however deep hashes, inserts, and
looks up without a depth limit.

---

Previous: [Functions and closures](functions-and-closures.md) | Next: [Generics and traits](generics-and-traits.md)
