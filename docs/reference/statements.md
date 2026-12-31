# Statements

An intentionally empty body is written `DO NOTHING`: a
function, method, constructor, branch, loop, or case block
with no statements is an error, and `DO NOTHING` states
that doing nothing is intended. `DO NOTHING` is also a
no-op statement in a non-empty body. Declaration member
bodies are not statement blocks: an empty structure, trait,
or implement block needs no `DO NOTHING`. A named block
closes with its kind and name (`END FUNCTION main`,
`END CLASS Counter`, `END STRUCTURE Point`,
`END ENUMERATION Shape`, `END TRAIT Named`,
`END IMPLEMENT Point`, `END PROPERTY name`,
`END ANNOTATION Name`;
`END CONSTRUCTOR` takes no name). The closing name must
match the opening name. Unnamed blocks (`IF`, `WHILE`,
`FOR`, `MATCH`, `ANNOTATIONS`, `ARRAY`) close with plain
`END`.

## Grammar

```text
block      = { statement } ;
statement  = variable | bind | expr-stmt
           | if | while | for | match-stmt | select
           | "BREAK" | "CONTINUE" | return | yield
           | defer | using | "DO" "NOTHING" ;
defer      = "DEFER" expr ;
using      = "USING" mode [ "SHADOW" ] ident ":" type "=" expr ":"
             block "END" ;
yield      = "YIELD" expr ;
mode       = ( "MUTABLE" | "IMMUTABLE" )
             ( "VALUE" | "REFERENCE" ) ;
variable   = mode [ "SHADOW" ] "VARIABLE" ident ":" type "=" expr
           | "VARIABLE" "(" bindings ")" "=" expr ;
bindings   = binding { "," binding } [ "," ] ;
binding    = mode [ "SHADOW" ] ident ":" type | "_" ;
bind       = "BIND" expr "TO" target ;
target     = ident { "." ident | "AT" expr } ;
if         = "IF" expr ":" block
             { "ELSE IF" expr ":" block }
             [ "ELSE" ":" block ] "END" ;
while      = "WHILE" expr ":" block "END" ;
for        = "FOR" mode [ "SHADOW" ] ident ":" type "IN" expr
             ":" block "END" ;
match-stmt = "MATCH" expr ":"
             { "CASE" pattern [ "IF" expr ]
               ( "THEN" expr | ":" block "END" ) } "END" ;
select     = "SELECT" ":" { select-case } "END" ;
select-case = "CASE" [ select-binding "=" ] expr "." "recv" "(" ")" ":"
                block "END"
            | "CASE" [ binding "=" ] expr "." "send" "(" expr ")"
                ":" block "END"
            | "CASE" "AFTER" "(" expr ")" ":" block "END"
            | "DEFAULT" ":" block "END" ;
select-binding = mode [ "SHADOW" ] ident | "_" ;
return     = "RETURN" [ expr ] ;
```

Statements are terminated by a newline. Indentation carries no
meaning. There are no top-level statements; a module is imports and
declarations, plus test blocks.

## Bindings

Every binding writes both mode axes: `IMMUTABLE VALUE VARIABLE`
declares an immutable value variable, `MUTABLE VALUE VARIABLE` a
mutable one, and `REFERENCE` in place of `VALUE` aliases a place
instead of copying it. Loop variables, match bindings, and
parameters carry the same mode prefix without `VARIABLE`, as in
`FOR MUTABLE VALUE name: TYPE IN ...:`. A `MUTABLE VALUE`
parameter is a mutable local copy. A `BIND` target must start
from a mutable variable; binding to an immutable variable is
diagnosed with a suggestion to declare it `MUTABLE VALUE VARIABLE`. Type annotations are
required: omitting one is diagnosed at the binding name with the
expected annotation and, when the initializer type is known, a concrete
suggested type. Strings are immutable: there is no `BIND` through a
string index.

Destructuring binds every tuple element at once: `VARIABLE (IMMUTABLE VALUE q: integer,
IMMUTABLE VALUE r: integer) = divmod(17, 5)`. Binding types are required and must match
the element types; the binding count must equal the tuple arity. `_`
discards an element and needs no type. The outer `VARIABLE`
carries no mode; every named element carries its own, so one
destructuring may mix immutable, mutable, value, and reference
bindings. Destructuring is not nested: a
binding is a name, not a pattern. The initializer evaluates once, before
any binding is declared, so bindings cannot refer to each other.

A binding that shadows a visible outer name must say so with
`SHADOW`, after the complete mode and before `VARIABLE`: `IMMUTABLE VALUE SHADOW VARIABLE count: integer = count + 1` reads the
outer `count` in its initializer, binds the new one for the rest
of the scope, and restores the outer binding at scope exit. The
same marker applies to parameters (`IMMUTABLE VALUE SHADOW width: integer`), loop
variables (`FOR IMMUTABLE VALUE SHADOW item: string IN items:`), pattern bindings
(`CASE Success(IMMUTABLE VALUE SHADOW value):`), destructuring bindings, select
bindings, and `USING` resources. The visible outer names include
the module-level value names of the module the binding is written
in: its own constants and functions (an overload set under its
shared name) and its import bindings of functions and
constants. A binding named after one of those must carry `SHADOW`
exactly as a binding shadowing an enclosing local must, and the
module-level name is visible again at scope exit. The visible
outer names also include enumeration variant names: the variants
of enumerations declared in the same module and the builtin
variants `Some`, `None`, `Success`, `Failure`, and the `JsonValue`
variants. A local variable, parameter, loop variable, or pattern
binding named `Circle` where the module declares
`ENUMERATION Shape: Circle(float)` must carry `SHADOW`, and so
must a binding named `Some`; with `SHADOW`, the name reads as the
binding and the variant stays available qualified, as in
`Shape::Circle(2.0)` and `Maybe::Some(7)`. Another
module's private names and variants are not visible and are not
shadowed, and neither are builtin functions or type names.
Shadowing without `SHADOW` is a compile error naming the shadowed binding and its
declaration position, `SHADOW` on a binding that shadows nothing
is a compile error, and redeclaration in the same scope is a
duplicate even with `SHADOW`.

A reference binding aliases a place instead of copying it:
`IMMUTABLE REFERENCE VARIABLE name: T = place`, or `MUTABLE REFERENCE
VARIABLE` when the binding may rebind to another place.
Destructuring marks each reference binding individually,
`VARIABLE (IMMUTABLE REFERENCE a: Counter, IMMUTABLE VALUE b: integer) = pair`, and
`FOR IMMUTABLE REFERENCE item: T IN xs:` aliases each array element.
Pattern bindings take the same prefix: `CASE Some(IMMUTABLE REFERENCE
n):`. See [Memory and sharing](memory.md#reference-binding).

```freya run
PRIVATE FUNCTION divmod(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE (integer, integer):
    RETURN (a / b, a % b)
END FUNCTION divmod

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    VARIABLE (MUTABLE VALUE q: integer, MUTABLE VALUE r: integer) = divmod(17, 5)

    BIND q + 1 TO q
    print(q)
    print(r)

    VARIABLE (_, IMMUTABLE VALUE only: integer) = divmod(20, 6)

    print(only)
END FUNCTION main
```

**Results**

```text
4
2
2
```

## Binding a new value

`BIND value TO target` stores a new value in an existing place:
a variable, a field such as `SELF.count`, an index such as
`values AT index`, or a reference binding. The declaration
initializer keeps its equals sign, because initialization is not
assignment. There are no compound assignment or increment
operators; an update states the new value in full, as in
`BIND count + 1 TO count`.

Target index expressions evaluate first, left to right, exactly
once; then the value evaluates; then the store happens through
the saved path. A compound update whose index has side effects
therefore saves the index in a variable first, so the value and
the target name the same element. Binding through a structure
field or tuple index requires a `MUTABLE VALUE VARIABLE` root.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    MUTABLE VALUE VARIABLE total: integer = 10

    BIND total + 5 TO total
    BIND total << 2 TO total
    BIND total + 1 TO total
    BIND total + 1 TO total
    print(total)

    MUTABLE VALUE VARIABLE pair: (integer, string) = (1, "a")

    BIND pair.0 + 41 TO pair.0
    print(pair.0)
END FUNCTION main
```

**Results**

```text
62
42
```

Mutating methods on a bare container (`push`, `pop`, `insert`,
`remove`, `sort`, `reverse`, `add`, `clear`) require an assignable
receiver place and write the updated spine back to it, so no other
binding observes the mutation (copy-on-write: in-place growth only
when the receiver spine is provably unshared). The same methods on a
`SHARED` container mutate the shell through any binding, and every
alias observes the change. A sort comparator must not mutate the
array being sorted: the attempt is a runtime error and the array
keeps its pre-sort contents. See [Memory and sharing](memory.md).

## Conditionals and loops

`IF`/`ELSE IF`/`ELSE` conditions must be `boolean`. `WHILE` repeats while
its condition holds. `BREAK` and `CONTINUE` apply to the innermost
loop.

The `FOR` loop iterates arrays, strings, ranges, maps, sets,
`Iterator OF T` values (including generators), and user iterators
implementing `Iterator OF T`. A container with an exact-form
`Iterator OF Item` implement iterates through that implement, and
the declared loop variable type must equal `Item`; a container
form with no such implement iterates its builtin elements, and
the declared type must equal the element type. `FOR IMMUTABLE VALUE i: integer IN 0..10:` binds `i` to 0
through 9, and `0..=10` includes 10. Range bounds are evaluated
once, before the first iteration.

Mutation during iteration: the iterable value and its length are
captured once before the first iteration. A bare array iterator sees
a spine snapshot, so mutating the bare array during iteration does
not change what the loop yields. A `SHARED` array iterator reads
elements live within the captured length, so `BIND value TO xs AT 1`
during iteration is visible when that index is reached; growth past
the captured length is not yielded, and shrinking below the current
position ends iteration. Rebinding the original variable does not
affect the loop. Strings are immutable. Map and set iteration runs
over a snapshot taken at loop start in both forms, so mutating the
collection during
iteration does not affect the snapshot.

A user iterator, including a container iterating through its
`Iterator` implement, advances in place when it is a named
variable or a place: a mutable field, tuple element, array
element, or map entry of a mutable or reference root, nested
through such steps, or a reference field. The place must be
mutable under the same rule as a mutable-self method receiver;
an immutable root or field is `E0601`. Its index and key
operands evaluate once before the loop. Each `next` advance
writes back into the place before the loop body runs and
before the loop ends on `None`, so `BREAK`, `CONTINUE`,
`RETURN`, and an error in the body each observe every advance
exactly once, and a second loop over the place resumes where
the first stopped. The place reloads before each advance, so
mutating or replacing it in the body is what the next
iteration advances; removing the map entry or shrinking the
array past the saved index makes the next advance a runtime
error. The write-back copy-on-writes a bare spine, so a bare
alias of the root or container does not observe the advance,
while a `SHARED` container iterator drains through its
aliases and a reference field advances through its cell. An
error inside `next` itself stores nothing, exactly as a
mutable-self method call on the place. A temporary iterator,
including a place rooted at a temporary, is owned by the
loop. An `Iterator OF T` adapter or generator and a
`SHARED DYNAMIC Iterator OF T` value are shared cursors whose
advance is already visible through their place, so nothing
stores back; a dynamic place still must be mutable, as a
named dynamic iterator must.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    MUTABLE VALUE VARIABLE xs: SHARED ARRAY OF integer = ARRAY 1, 2, 3 END AS SHARED ARRAY OF integer

    FOR IMMUTABLE VALUE x: integer IN xs:
        IF x EQUAL 1:
            BIND 20 TO xs AT 1
        END

        print(x)
    END
END FUNCTION main
```

**Results**

```text
1
20
3
```

```freya run
PRIVATE STRUCTURE Counter:
    PUBLIC MUTABLE VALUE FIELD current: integer
    PUBLIC MUTABLE VALUE FIELD limit: integer
END STRUCTURE Counter

IMPLEMENT Iterator OF integer FOR Counter:
    PUBLIC FUNCTION next(MUTABLE VALUE SELF: Counter) RETURNS IMMUTABLE VALUE Maybe OF integer:
        IF SELF.current GREATER THAN OR EQUAL SELF.limit:
            RETURN None
        END

        IMMUTABLE VALUE VARIABLE value: integer = SELF.current

        BIND SELF.current + 1 TO SELF.current

        RETURN Some(value)
    END FUNCTION next
END IMPLEMENT Counter

PRIVATE STRUCTURE Holder:
    PUBLIC MUTABLE VALUE FIELD counter: Counter
END STRUCTURE Holder

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    MUTABLE VALUE VARIABLE holder: Holder = NEW Holder(counter: NEW Counter(current: 0, limit: 3))

    FOR IMMUTABLE VALUE n: integer IN holder.counter:
        print(n)

        BREAK
    END

    FOR IMMUTABLE VALUE n: integer IN holder.counter:
        print(n)
    END

    print(holder.counter.current)
END FUNCTION main
```

**Results**

```text
0
1
2
3
```

## Match statements

A match statement takes `CASE` arms in two forms: an inline arm,
`CASE IMMUTABLE VALUE pattern THEN expression`, holding one expression, and a block
arm, `CASE pattern:` with a block ending in `END`. It is
exhaustive, with the same pattern rules as the match expression.
A match statement returns on every path only when every arm
returns.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE maybe: Maybe OF integer = Some(41)

    MATCH maybe:
        CASE Some(IMMUTABLE VALUE value):
            print(value + 1)
        END

        CASE None THEN print(0)
    END
END FUNCTION main
```

**Results**

```text
42
```

## Select statements

`SELECT` waits until one case can proceed, then runs that
arm only. `SELECT`, `CASE`, `DEFAULT`, and `AFTER` are
contextual: they are recognized at the start of a select
statement and inside it, and remain ordinary identifiers
elsewhere. At least one case is required, at most one
`DEFAULT`, and at most 63 cases.

A receive case `CASE IMMUTABLE VALUE value = channel.recv():` binds
`Maybe OF T`; a send case `CASE IMMUTABLE VALUE ok = channel.send(item):`
binds `boolean`. The binding is immutable, scoped to its arm,
and may be omitted or written `_ =`. Channel expressions,
send values, and `AFTER` durations (an `integer` count of
milliseconds; negative is a runtime error) are evaluated
once, in source order, before waiting. Several `AFTER`
cases are allowed; the earliest deadline wins.

Ready communication cases are chosen by a rotating start
index, not source order. A receive case whose channel is
closed and drained is excluded from the wait set and never
delivers `None`; queued values on a closed channel still
deliver `Some`. If every case is such a receive and no
send, `AFTER`, or `DEFAULT` case remains, select is a
runtime error: `select has no live cases: every receive
channel is closed and drained`. A send case on a closed
channel is ready and binds `FALSE`, as does a send still
waiting when its channel closes. An expired `AFTER` loses
to a ready communication case and wins over `DEFAULT`;
`DEFAULT` runs only when no communication case is ready.
Once a send case is chosen and waiting for a receiver on a
rendezvous channel, `AFTER` and `DEFAULT` no longer
interrupt it; closing the channel resolves it with `FALSE`.

Inside an asynchronous function select suspends the task; in other
code it blocks the current thread. Cancellation of an asynchronous
select removes a send that has not landed and unregisters
its cases. `BREAK` and `CONTINUE` in an arm apply to the
enclosing loop, and a select returns on every path only
when every arm returns.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: unbounded)

    ch.close()

    SELECT:
        CASE IMMUTABLE VALUE value = ch.recv():
            print(value.value_or(-1))
        END

        DEFAULT:
            print("closed and drained")
        END
    END
END FUNCTION main
```

**Results**

```text
closed and drained
```

## Return and yield

`RETURN` with a value returns from a non-void function; bare
`RETURN` ends a `void` function, a generator, or a test early. A
non-void function must return a value of the declared type on every
path. A path ending in `exit(...)` counts as returning.

`YIELD EXPR` is a statement, not an expression, and is valid only
directly in a generator body: a nested ordinary anonymous
function cannot yield
for its enclosing generator, and methods cannot be generators. See
[Iterators and generators](../guide/iterators-and-generators.md#generators).

## Scope cleanup: defer and using

`DEFER EXPR` registers `expr` to run when the enclosing block
exits. `USING MUTABLE VALUE name: Type = EXPR:` binds a resource for the block
and calls `name.close()` when the block exits; a type without a
`close` method is a compile error.

```freya run
PRIVATE STRUCTURE Connection:
    PUBLIC MUTABLE VALUE FIELD name: string
END STRUCTURE Connection

IMPLEMENT Connection:
    PUBLIC FUNCTION close(MUTABLE VALUE SELF: Connection) RETURNS IMMUTABLE VALUE void:
        print("closed " + SELF.name)
    END FUNCTION close
END IMPLEMENT Connection

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    DEFER print("main cleanup")

    USING MUTABLE VALUE conn: Connection = NEW Connection(name: "db"):
        DEFER print("block cleanup")
        print("using " + conn.name)
    END

    print("after block")
END FUNCTION main
```

**Results**

```text
using db
block cleanup
closed db
after block
main cleanup
```

Cleanups run last-registered first (LIFO) on every exit path,
interleaved with local release in reverse declaration order:
a local declared after a cleanup registration is released
before that cleanup runs, and a suspended generator or
future held by a local runs its own cleanups at that point
in the order, in the VM and the JIT alike:
falling off the block, `RETURN`, `BREAK`, `CONTINUE`, the
`OTHERWISE ERROR` early return, a runtime error unwinding through the frame, and
asynchronous task cancellation. A generator's cleanups run when the
generator finishes or fails, or when a suspended generator is
dropped, not when it yields; a suspended future's cleanups run
when it is dropped or cancelled. The cleanup expression captures
variables implicitly, so it observes the value at exit
time; `DEFER` and `USING` cleanups take no
capture list. Inside an asynchronous function a cleanup may
`AWAIT`: the cleanup is an asynchronous cleanup driven to
completion at scope exit, so `DEFER AWAIT task` and `DEFER
AWAIT group.join()` consume the task or group at exit.
`DEFER detach_task(task)` and `DEFER detach_group(group)`
consume the same way. Borrowing before exit is fine, a second
consumption is a compile error (`E1604`), and a borrow-only
cleanup consumes nothing.
If a cleanup itself fails or calls `exit`, the remaining
cleanups still run; the first failure or exit propagates, and a
cleanup failure or exit during unwinding never replaces the
original error or exit. `exit` unwinds through deferred
cleanups like a return.

---

Previous: [Expressions](expressions.md) | Next: [Declarations](declarations.md)
