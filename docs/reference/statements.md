# Statements

## Grammar

```text
block      = { statement } ;
statement  = variable | assign | compound | incdec | expr-stmt
           | if | while | for | match-stmt | select
           | "break" | "continue" | return | yield
           | defer | using ;
defer      = "defer" expr ;
using      = "using" [ "shadow" ] ident ":" type "=" expr ":" block
             "end" ;
yield      = "yield" expr ;
variable        = [ "mutable" ] [ "shadow" ] [ "reference" ]
             "variable" ident ":" type "=" expr
           | [ "mutable" ] "variable" "(" bindings ")" "=" expr ;
bindings   = binding { "," binding } [ "," ] ;
binding    = [ "mutable" ] [ "shadow" ] [ "reference" ] ident
             ":" type | "_" ;
assign     = target "=" expr ;
compound   = target compound-op expr ;
compound-op = "+=" | "-=" | "*=" | "/=" | "%=" | "&=" | "|=" | "^="
            | "<<=" | ">>=" | "**=" ;
incdec     = ( "++" | "--" ) target | target ( "++" | "--" ) ;
target     = ident { "." ident | "[" expr "]" } ;
if         = "if" expr ":" block
             { "else if" expr ":" block }
             [ "else" ":" block ] "end" ;
while      = "while" expr ":" block "end" ;
for        = "for" [ "mutable" ] [ "shadow" ]
             [ "reference" | "variable" ] ident ":" type "in" expr
             ":" block "end" ;
match-stmt = "match" expr ":"
             { "case" pattern [ "if" expr ]
               ( "=>" expr | ":" block "end" ) } "end" ;
select     = "select" ":" { select-case } "end" ;
select-case = "case" [ select-binding "=" ] expr "." "recv" "(" ")" ":"
                block "end"
            | "case" [ binding "=" ] expr "." "send" "(" expr ")"
                ":" block "end"
            | "case" "after" "(" expr ")" ":" block "end"
            | "default" ":" block "end" ;
select-binding = [ "shadow" ] ident | "_" ;
return     = "return" [ expr ] ;
```

Statements are terminated by a newline. Indentation carries no
meaning. There are no top-level statements; a module is imports and
declarations, plus test blocks.

## Bindings

`variable` declares an immutable variable; `mutable variable` declares a
mutable one. Loop variables
are immutable unless declared `for mutable variable name: type in ...:`,
match bindings are immutable, and parameters are immutable unless
declared `mutable variable`. A `mutable variable` parameter is a mutable
local copy. Assignment requires the target to start from a mutable
variable; assigning to an immutable variable is diagnosed with a
suggestion to declare it `mutable variable`. Type annotations are
required: omitting one is diagnosed at the binding name with the
expected annotation and, when the initializer type is known, a concrete
suggested type. Strings are immutable: there is no assignment through a
string index.

Destructuring binds every tuple element at once: `variable (q: integer,
r: integer) = divmod(17, 5)`. Binding types are required and must match
the element types; the binding count must equal the tuple arity. `_`
discards an element and needs no type. Plain `variable` destructuring
makes every named binding immutable; `mutable variable` destructuring
makes every named binding mutable. Destructuring is not nested: a
binding is a name, not a pattern. The initializer evaluates once, before
any binding is declared, so bindings cannot refer to each other.

A binding that shadows a visible outer name must say so with
`shadow`, in modifier order mutable, shadow, reference, variable:
`shadow variable count: integer = count + 1` reads the outer
`count` in its initializer, binds the new one for the rest of the
scope, and restores the outer binding at scope exit. The same
marker applies to parameters (`shadow width: integer`), loop
variables (`for shadow item: string in items:`), pattern bindings
(`case Success(shadow value):`), destructuring bindings, select
bindings, and `using` resources. Shadowing without `shadow` is a
compile error naming the shadowed binding and its declaration
position, `shadow` on a binding that shadows nothing is a compile
error, and redeclaration in the same scope is a duplicate even
with `shadow`. Macro-generated bindings are exempt.

A reference binding aliases a place instead of copying it:
`reference variable name: T = place`, or `mutable reference
variable` when the binding may rebind to another place.
Destructuring marks each reference binding individually,
`variable (reference a: Counter, b: integer) = pair`, and
`for reference item: T in xs:` aliases each array element.
Pattern bindings take the same prefix: `case Some(reference
n):`. See [Memory and sharing](memory.md#reference-binding).

```freya run
private function divmod(a: integer, b: integer) returns (integer, integer):
    return (a / b, a % b)
end

private function main() returns void:
    mutable variable (q: integer, r: integer) = divmod(17, 5)
    q += 1
    print(q)
    print(r)
    variable (_, only: integer) = divmod(20, 6)
    print(only)
end
// output:
// 4
// 2
// 2
```

## Assignment

Plain assignment evaluates the value first, then index expressions
left to right. Compound assignment evaluates target index
expressions exactly once, left to right, then the right-hand side,
then loads the current target value, applies the operator, and
stores through the same path. `++` and `--` are statements only, in
prefix or postfix form, and step an `integer` or `float` target by one;
they are not expressions and produce no value, so there is no
pre/post value distinction. Assignment through a structure field or
tuple index requires a `mutable variable` root.

```freya run
private function main() returns void:
    mutable variable total: integer = 10
    total += 5
    total <<= 2
    total++
    ++total
    print(total)
    mutable variable pair: (integer, string) = (1, "a")
    pair.0 += 41
    print(pair.0)
end
// output:
// 62
// 42
```

Mutating array methods (`push`, `pop`, `insert`, `remove`, `sort`,
`reverse`) require a mutable variable receiver and write the result back
to it, so other aliases of the old array do not observe the mutation
(copy-on-write: in-place growth only when the receiver is provably
unaliased). Map and set mutation is in place and needs no `mutable
variable` receiver. See [Memory and sharing](memory.md).

## Conditionals and loops

`if`/`else if`/`else` conditions must be `boolean`. `while` repeats while
its condition holds. `break` and `continue` apply to the innermost
loop.

The `for` loop iterates arrays, strings, ranges, maps, sets,
`Iterator<T>` values (including generators), and user iterators
implementing `Iterator<T>`. The declared loop variable type must
equal the element type. `for i: integer in 0..10:` binds `i` to 0
through 9, and `0..=10` includes 10. Range bounds are evaluated
once, before the first iteration.

Mutation during iteration: the iterable value and its length are
captured once before the first iteration. Array elements are read
live, so assigning `xs[1]` during iteration is visible when that
index is reached; reassigning the original variable does not affect
the loop, and arrays cannot grow, so the length never changes under
the loop. Strings are immutable. Map and set iteration runs over a
snapshot taken at loop start, so mutating the collection during
iteration does not affect the snapshot. A named user iterator
advances in place; a temporary iterator is owned by the loop.

```freya run
private function main() returns void:
    mutable variable xs: integer[] = [1, 2, 3]
    for x: integer in xs:
        if x == 1:
            xs[1] = 20
        end
        print(x)
    end
end
// output:
// 1
// 20
// 3
```

## Match statements

A match statement takes `case` arms in two forms: an inline arm,
`case pattern => expression`, holding one expression, and a block
arm, `case pattern:` with a block ending in `end`. It is
exhaustive, with the same pattern rules as the match expression.
A match statement returns on every path only when every arm
returns.

```freya run
private function main() returns void:
    variable maybe: Option<integer> = Some(41)
    match maybe:
        case Some(value):
            print(value + 1)
        end
        case None => print(0)
    end
end
// output:
// 42
```

## Select statements

`select` waits until one case can proceed, then runs that
arm only. `select`, `case`, `default`, and `after` are
contextual: they are recognized at the start of a select
statement and inside it, and remain ordinary identifiers
elsewhere. At least one case is required, at most one
`default`, and at most 63 cases.

A receive case `case value = channel.recv():` binds
`Option<T>`; a send case `case ok = channel.send(item):`
binds `boolean`. The binding is immutable, scoped to its arm,
and may be omitted or written `_ =`. Channel expressions,
send values, and `after` durations (an `integer` count of
milliseconds; negative is a runtime error) are evaluated
once, in source order, before waiting. Several `after`
cases are allowed; the earliest deadline wins.

Ready communication cases are chosen by a rotating start
index, not source order. A receive case whose channel is
closed and drained is excluded from the wait set and never
delivers `None`; queued values on a closed channel still
deliver `Some`. If every case is such a receive and no
send, `after`, or `default` case remains, select is a
runtime error: `select has no live cases: every receive
channel is closed and drained`. A send case on a closed
channel is ready and binds `false`, as does a send still
waiting when its channel closes. An expired `after` loses
to a ready communication case and wins over `default`;
`default` runs only when no communication case is ready.
Once a send case is chosen and waiting for a receiver on a
rendezvous channel, `after` and `default` no longer
interrupt it; closing the channel resolves it with `false`.

Inside an asynchronous function select suspends the task; in other
code it blocks the current thread. Cancellation of an asynchronous
select removes a send that has not landed and unregisters
its cases. `break` and `continue` in an arm apply to the
enclosing loop, and a select returns on every path only
when every arm returns.

```freya run
private function main() returns void:
    variable ch: Channel<integer> = new Channel<integer>(capacity: unbounded)
    ch.close()
    select:
        case value = ch.recv():
            print(value.value_or(-1))
        end
        default:
            print("closed and drained")
        end
    end
end
// output:
// closed and drained
```

## Return and yield

`return` with a value returns from a non-void function; bare
`return` ends a `void` function, a generator, or a test early. A
non-void function must return a value of the declared type on every
path. A path ending in `exit(...)` counts as returning.

`yield expr` is a statement, not an expression, and is valid only
directly in a generator body: a nested ordinary anonymous
function cannot yield
for its enclosing generator, and methods cannot be generators. See
[Iterators and generators](../guide/iterators-and-generators.md#generators).

## Scope cleanup: defer and using

`defer expr` registers `expr` to run when the enclosing block
exits. `using name: Type = expr:` binds a resource for the block
and calls `name.close()` when the block exits; a type without a
`close` method is a compile error.

```freya run
private structure Connection:
    public field name: string
end

implement Connection:
    public function close(mutable variable self: Connection) returns void:
        print("closed " + self.name)
    end
end

private function main() returns void:
    defer print("main cleanup")
    using conn: Connection = new Connection(name: "db"):
        defer print("block cleanup")
        print("using " + conn.name)
    end
    print("after block")
end
// output:
// using db
// block cleanup
// closed db
// after block
// main cleanup
```

Cleanups run last-registered first (LIFO) on every exit path:
falling off the block, `return`, `break`, `continue`, the `?`
early return, a runtime error unwinding through the frame, and
asynchronous task cancellation. A generator's cleanups run when the
generator finishes or fails, or when a suspended generator is
dropped, not when it yields; a suspended future's cleanups run
when it is dropped or cancelled. The cleanup expression captures
variables implicitly, so it observes the value at exit
time; `defer` and `using` cleanups take no
capture list.
If a cleanup itself fails or calls `exit`, the remaining
cleanups still run; the first failure or exit propagates, and a
cleanup failure or exit during unwinding never replaces the
original error or exit. `exit` unwinds through deferred
cleanups like a return.

---

Previous: [Expressions](expressions.md) | Next: [Declarations](declarations.md)
