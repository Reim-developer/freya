# Structures, enumerations, and pattern matching

## Structures and methods

A `structure` groups named fields. Construction is written with
`new`, positional arguments in field declaration order or named
arguments by field name, and sets every field exactly once.
Structures copy by value on assignment, argument passing, and
return; arrays, strings, maps, and sets are shared references.

```freya run
private structure Point:
    public field x: integer
    public field y: integer
end

private function manhattan(p: Point) returns integer:
    return p.x + p.y
end

private function main() returns void:
    variable points: Point[] = [new Point(1, 2), new Point(3, 4)]
    mutable variable total: integer = 0
    for p: Point in points:
        total += manhattan(p)
    end
    print(total)
end
// output:
// 10
```

Methods live in `implement` blocks. The first parameter is `self`; a `mutable
variable self` method writes its mutated copy back to the receiver
variable when it returns, so it must be called on a mutable variable.

```freya run
private structure Counter:
    public field current: integer
    public field limit: integer
end

implement Counter:
    public function advance(mutable variable self: Counter) returns integer:
        variable value: integer = self.current
        self.current += 1
        return value
    end
    public function remaining(self: Counter) returns integer:
        return self.limit - self.current
    end
end

private function main() returns void:
    mutable variable counter: Counter = new Counter(current: 0, limit: 3)
    print(counter.advance())
    print(counter.advance())
    print(counter.remaining())
end
// output:
// 0
// 1
// 1
```

## Classes

A `class` is constructed with `new` as well. Named arguments to
an explicit constructor bind its parameters in any order; a
class with no constructor is constructed from its fields by
name, exactly like a structure.

```freya run
private class Account:
    private field owner: string
    private field balance: integer
    public constructor(owner: string, opening: integer):
        self.balance = opening
    end
    public function describe(self: Account) returns string:
        return "{self.owner}: {self.balance}"
    end
end

private class Duo:
    public field first: integer
    public field second: integer
end

private function main() returns void:
    variable account: Account = new Account(opening: 7, owner: "ada")
    variable duo: Duo = new Duo(second: 2, first: 1)
    print(account.describe())
    print(duo.first + duo.second)
end
// output:
// ada: 7
// 3
```

## Tuples

A tuple type `(integer, string)` groups values without naming fields.
Elements are read by numeric index, and destructuring binds every
element at once. A one-element tuple is written `(integer,)`; there is
no zero-element tuple, because `void` is that type.

```freya run
private function divmod(a: integer, b: integer) returns (integer, integer):
    return (a / b, a % b)
end

private function main() returns void:
    variable pair: (integer, string) = (42, "freya")
    print(pair.0)
    print(pair.1)
    variable (q: integer, r: integer) = divmod(17, 5)
    print(q)
    print(r)
end
// output:
// 42
// freya
// 3
// 2
```

## Enumerations and Option

An `enumeration` variant carries zero or one payload value, constructed
with the qualified name. `Option<T>` and `Result<T, E>` are builtin
enumerations for absence and failure; there is no null.

```freya run
private enumeration Shape:
    Circle(float)
    Point
end

private function area(shape: Shape) returns float:
    return match shape { case Circle(radius) => radius * radius, case Point => 0.0 }
end

private function main() returns void:
    print(area(Shape::Circle(2.0)))
    print(area(Shape::Point))
    variable maybe: Option<integer> = Some(41)
    print(maybe.value_or(0) + 1)
end
// output:
// 4
// 0
// 42
```

## Match

`match` is an expression with `=>` arms and a statement with
colon/`end` arms. Patterns nest, bind names, test literals and
ranges, destructure tuples and structures, and take guards. Matching
is exhaustive: a match that does not cover every value is a type
error naming a witness pattern, and an arm that can never match is
an unreachable-arm error.

```freya run
private structure Point:
    public field x: integer
    public field y: integer
end

private function classify(value: Option<Option<integer>>) returns string:
    return match value {
        case Some(Some(0)) => "zero",
        case Some(Some(n)) if n > 10 => "big",
        case Some(Some(n)) => "small",
        case Some(None) => "inner none",
        case None => "none"
    }
end

private function main() returns void:
    print(classify(Some(Some(0))))
    print(classify(Some(Some(20))))
    print(classify(None))
    variable point: Point = new Point(x: 0, y: 7)
    print(match point { case Point { x: 0, y } => y, case Point { x, .. } => x })
    print(match 5 { case 0 => "zero", case 1..5 => "low", case 5..=10 => "mid", case _ => "high" })
end
// output:
// zero
// big
// none
// 7
// mid
```

A guarded arm contributes no coverage to exhaustiveness, because
the guard may be false. Bindings are immutable, and `_` matches
anything without binding.

Forgetting a case is caught before the program runs:

```freya compile-error
private function describe(value: Option<integer>) returns string:
    return match value { case Some(n) => "some" }
end
// error: not exhaustive
```

## Maps and sets

`Map<K, V>` and `Set<T>` are builtin hash collections with literal
syntax and insertion-order iteration. They are shared mutable
references: `insert` and `add` mutate in place and aliases observe
the change, unlike array write-back.

```freya run
private function main() returns void:
    variable scores: Map<string, integer> = Map<string, integer> { "b": 2, "a": 1 }
    print(len(scores))
    for entry: (string, integer) in scores:
        print(entry.0)
    end
    variable seen: Set<integer> = Set<integer> { 1, 2, 3 }
    print(2 in seen)
    print(scores.get("b").value_or(0) + 1)
    print(scores.get("missing").is_none())
end
// output:
// 2
// b
// a
// true
// 3
// true
```

Indexing a map with an absent key is a runtime error; `get` is the
explicit optional form. Key types must be hashable: scalars,
strings, characters, ranges, tuples of hashable types, and enumerations with
hashable payloads. `float` keys are a type error, because NaN
cannot be a key.

---

Previous: [Functions and closures](functions-and-closures.md) | Next: [Generics and traits](generics-and-traits.md)
