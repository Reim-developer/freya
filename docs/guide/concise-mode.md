# Concise mode

Freya is explicit by default: annotations are mandatory, calls
carry parentheses, and `>>` is right shift. Concise mode is the
opt-in opposite for one file: a symbol-heavy surface syntax in
the spirit of Haskell, enabled only by an explicit header as the
first declaration in the file. It is advanced syntax for readers
who want it; readability inside a concise file is the author's
responsibility. Nothing leaks across files: an importing file
keeps its own mode, and a concise file may still write ordinary
explicit declarations, including a `host function`
declaration, which concise application then calls by
juxtaposition like any other function.

```freya run
enable: concise;

solve = map (+1) >> filter (>0) >> sum
main = print $ solve [1, -2, 3]
// output:
// 6
```

Concise syntax desugars to the ordinary typed AST before
checking, so the checker, IR, VM, JIT, and C++ code generation
see the same program an explicit file would produce. There are
no new runtime semantics, no laziness, and no custom operators.

## Application, currying, and sections

Juxtaposition is function application and binds tighter than
every binary operator. Arguments are atoms; a compound argument
is parenthesized or piped. A call with fewer arguments than
parameters is a partial application, and applying a function
value to more arguments than it takes applies the returned
function to the rest. Adjacency is semantic: `f(x)` is an
ordinary call, `f (x)` is juxtaposition, `xs[0]` is indexing,
and `xs [0]` applies `xs` to an array argument. The formatter
preserves this adjacency in concise files.

Operator sections are one-argument lambdas, and an operator
alone is a two-argument lambda. In a section, `^` and `**` are
power; elsewhere in a concise file `^` keeps its ordinary
bitwise-xor meaning. `(-3)` is a negative literal, not a
section; `(-x)` is the subtract section.

```freya run
enable: concise;

add x y = x + y
inc = add 1
main = do
    print $ inc 41
    print $ fold (+) 0 [1, 2, 3]
    print $ (2*) 21
end
// output:
// 42
// 6
// 42
```

The lambda form is `\x y -> body`, with optional parameter
annotations. Concise lambdas capture free variables
implicitly and are exempt from capture lists; that exemption
is part of the concise opt-in. An `anonymous function`
written in a concise file is the explicit form and still
declares its captures with `[capture name]` or
`[auto capture]`, exactly as in an explicit file. `$` is low-precedence application, so
`print $ f x` reads as `print (f x)` without parentheses.

```freya run
enable: concise;

main = do
    var total = 40
    var add: Function(int) -> int = \x -> x + total
    print $ add 2
    print $ map (\x: int -> x * x) [1, 2, 3] |> sum
end
// output:
// 42
// 14
```

The lambda `\x -> x + total` captures `total` with no capture
list, and its parameter type comes from the `Function(int) -> int`
annotation; the second lambda annotates its parameter directly.
The same closure in an explicit file is the `anonymous function`
form with `[capture total]`; see
[Functions and closures](functions-and-closures.md#capture-rules).

## Composition and pipeline

`f >> g` composes two function-like sides: lambdas, prelude
names, and juxtaposition applications, which are partial
application candidates. A value on the left pipes through the
right side instead, the same reading as `|>`. A value produced
by a juxtaposition application pipelines with `|>`:
`solve xs |> sum`. In a concise file `>>` is never right shift;
write the shift in an explicit file or as a named helper.

The concise prelude is `map`, `filter`, `fold`, `sum`, `count`,
`collect`, `even`, and `odd`. `map f xs` is `xs.map(f)`,
`filter p xs` is `xs.filter(p)`, and `fold f init xs` is
`xs.fold(init, f)`. Partial forms compose because each stage
beta-reduces to a method call on its receiver, so an array, a
range, or an `Iterator` all feed the next stage. The prelude is
numeric-first: an unannotated element type defaults to `int`,
and other element types keep the explicit method form or an
annotated closure parameter.

## Pattern equations and guards

Consecutive equations with the same name and arity merge into
one function whose body matches on the parameters. Patterns
cover literals, bindings, wildcards, tuples, and variant
application such as `(Some x)`. A guard follows `|` on the
equation line or on following guard lines.

```freya run
enable: concise;

fib 0 = 0
fib 1 = 1
fib n = fib (n - 1) + fib (n - 2)

classify x
    | x < 0 = "negative"
    | x == 0 = "zero"
    | true = "positive"

unwrap_or d (Some x) = x
unwrap_or d None = d

main = do
    print $ fib 15
    print $ classify (-3)
    print $ unwrap_or 0 (Some 41)
end
// output:
// 610
// negative
// 41
```

`Some` and `None` patterns infer an `Option` parameter with a
fresh type parameter, and `Ok` and `Err` infer a `Result`. A
juxtaposition call to such a generic equation infers its type
arguments from the argument types; explicit calls still require
explicit type arguments.

## Comprehensions, var, and do

A comprehension takes one generator and any number of guards,
and desugars to `filter`, `map`, and `collect`. Nest
comprehensions for more generators. `[1..5]` as a generator
source is the range `1..5`.

```freya run
enable: concise;

main = print $ sum [x * x | x <- [1..5], even x]
// output:
// 20
```

`var x = e in body` binds an immutable local, `mutable var x = e
in body` binds a mutable one, and `do ... end` is a statement
block as an expression; a `return` inside yields the block value.
Inside a concise file, `var`, `mutable var`, destructuring
bindings, and `for` variables may omit the annotation and take
the type of the initializer or iterable. The explicit constructor
form also works in concise files: `new Point(3, 4)` and the
juxtaposition form `Point 3 4` build the same value, and a
`mutable var` binding may be reassigned or passed to a
`mutable var self` method exactly as in explicit mode. The removed
`let` spelling is diagnosed in concise files too, with a
suggestion to write `var` or `mutable var`.

## Concise classes

A concise class declares public fields separated by `|`, with
an optional method block. The constructor takes every field in
order and applies by juxtaposition. Methods are equations with
an implicit `self`; bare field names read as `self.field`
unless a parameter shadows them, and a method with no
parameters is a property.

```freya run
enable: concise;

Point = class x: int | y: int:
    norm2 = x * x + y * y
    scale k = Point (x * k) (y * k)
end

main = do
    var p = Point 3 4
    print p.norm2
    print $ (p.scale 2).norm2
end
// output:
// 25
// 100
```

## Local inference and its limits

Inference is local only, and only in concise files:

- Lambda parameters take the expected function type where one
  is known, otherwise their first constraining use in the body:
  a call argument position, an iterator-method receiver, or a
  binary operand against a literal. Numeric uses default to
  `int`.
- Equation parameters take an annotation, their pattern shape,
  or their first constraining use in guards and bodies.
- Return types come from the body; inconsistent returns are a
  diagnostic.
- `var`, `mutable var`, destructuring, and `for` bindings take the
  initializer or iterable type.

Anything ambiguous is a diagnostic asking for an annotation,
never a guess:

```freya compile-error
enable: concise;

f x = x
main = print $ f 1
// error: cannot infer the type of parameter 'x'
```

The header must be the first declaration in the file, and the
only mode is `enable: concise;`. A file without the header
rejects equation-shaped declarations, so concise syntax never
appears by accident.

---

Previous: [Functions and closures](functions-and-closures.md) | Next: [Structs, enums, and pattern matching](data-types.md)
