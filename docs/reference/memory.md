# Memory and sharing

## Copy and share

Structures, classes, enumerations, and tuples copy by value on assignment,
argument passing, and return: a class value is a structure value, so
mutating a copy through a `MUTABLE VALUE SELF` method or a property
setter does not affect the original, apart from shared fields inside it.
Scalars are values. Strings are immutable values. Closure environments,
iterator adapter and generator state, and captured `MUTABLE VALUE
VARIABLE` cells are shared references: assigning one binds another name
to the same heap value.

Containers state their sharing in the type. A bare `ARRAY OF T`,
`Map OF K TO V`, or `Set OF T` is a value container: assignment,
argument passing, return, and field storage copy it, and no mutation
through one bare binding is ever observable through another. The copy
is shallow and may share a spine internally as copy-on-write; the
first mutation through a binding whose spine is shared clones the
spine before writing. Elements follow their own type: a `SHARED`
element still aliases, and a bare element container copy-on-writes on
its own mutation. A `SHARED ARRAY OF T`, `SHARED Map OF K TO V`, or
`SHARED Set OF T` aliases one shell on assignment, argument passing,
return, and field storage: every mutation, including array growth and
element assignment, is visible through every alias, and the shell
identity is stable across growth. A trait object is written `SHARED
DYNAMIC Trait`: copying it aliases the same concrete value, so a
`MUTABLE VALUE SELF` trait method call through one alias is visible
through every alias; this is the shared, dynamically dispatched form
of a structure or class value. See [Classes](classes.md) and
[Traits](traits.md#trait-objects-dynamic-trait). `SHARED` applies only
to `ARRAY`, `Map`, `Set`, and `DYNAMIC` types; `SHARED string` and
`SHARED` on a scalar, structure, enumeration, function, `Future`,
`Task`, or non-dynamic `Iterator` type are plain errors. A bare
`DYNAMIC Trait` does not name a type.

Conversion between the bare and `SHARED` forms is explicit only.
`value AS SHARED ARRAY OF T` creates the shared form from a bare
value, and `shared AS ARRAY OF T` creates a bare value with a cloned
spine; the same conversions apply to `Map` and `Set`. A same-form
`AS` conversion is a redundant-conversion error. No implicit
conversion exists in assignment, argument passing, return, branch,
enumeration payload, or array element position, and a container
literal is bare: assigning a literal to a `SHARED` annotation is a
type mismatch until the literal is converted with `AS` or `share()`.
The method sugar states the same conversions: `clone()` on a bare or
`SHARED` container returns a bare shallow clone, and `share()`
returns the `SHARED` form, aliasing the receiver when it is already
shared.

Mutation rules follow the form, and the difference is explicit:

- A bare container mutating method (`push`, `pop`, `insert`,
  `remove`, `sort`, `reverse`, `add`, `clear`) writes the updated
  spine back to its receiver place, so the receiver must be an
  assignable place: a mutable or reference root with no immutable
  value field on the path. Element assignment `BIND value TO xs AT i`
  likewise copy-on-writes a shared spine before writing. Other
  bindings never observe the mutation. Growth is copy-on-write,
  mutating in place only when the receiver spine is provably
  unshared, so builder loops grow geometrically instead of copying
  per step.
- A `SHARED` container mutating method mutates the shell and rebinds
  no place, so it is allowed through an immutable binding, field, or
  element, and every alias observes the change. Sorting a `SHARED`
  array sorts a copy of the spine and swaps it into the shell.
- A sort comparator must not mutate the array being sorted, through
  a `SHARED` alias, a captured or reference binding, or a field or
  index place: `push`, `pop`, `insert`, `remove`, `reverse`,
  `clear`, a nested `sort`, an element `BIND`, and rebinding the
  sorted binding are a runtime error naming the sort comparator
  mutation. The attempted mutation does not happen and the sort
  installs nothing, so the array keeps its pre-sort contents.
  Mutating a different array, including a bare copy of the sorted
  array reached through another field, index, tuple, or payload
  place, and sorting a different array inside the comparator are
  unaffected: a bare copy is a different array under value
  semantics, and only the exact sorted place (or a `SHARED` alias
  of the sorted shell) is protected. Replacing an ancestor place,
  or moving or removing the sorted element inside an ancestor
  array, so the sorted place would change is the same mutation;
  a sibling change, an append to the ancestor, and an
  identity-preserving ancestor replacement stand, at any
  ancestor depth.
- A `MUTABLE VALUE SELF` method mutates a copy and writes it back
  to the receiver place on return: a mutable variable, or a
  mutable field, tuple element, array element, or map entry of
  a mutable or reference root. Through a `SHARED DYNAMIC`
  value the write-back lands in the shared concrete value, so every
  alias observes it.
- A captured `MUTABLE VALUE VARIABLE` is a shared cell; a captured
  immutable binding is a copy made at closure creation (for a
  container, the value or shell its type states).

Equality is by contents in both forms, and `EQUAL` and `NOT EQUAL`
compare across forms: a `SHARED` container equals a bare container
with the same contents, recursively at every nesting level. Cyclic
shared values compare coinductively. Containers are not hashable in
either form and cannot be map keys or set elements. `IDENTICAL TO`
remains a reference-place comparison. Iteration over a bare array
sees a spine snapshot: mutating the bare container after the iterator
is created does not change what the iterator yields. Iteration over a
`SHARED` array observes element writes within the length snapshot
taken at iterator creation; growth past that length is not yielded,
and shrinking below the current position ends iteration. Map and set
iterators snapshot their entries and elements in both forms.

Sending a container over a channel snapshots it at send time. The
sharing graph inside the transferred value is preserved for `SHARED`
containers, including cycles, while identity with the sender is cut
at the thread boundary. JSON and standard library APIs return bare
containers, and a bare parameter does not accept a `SHARED` argument
implicitly, nor the reverse. Reflection type names include the
`SHARED` form. Trait identity includes the form as well: the bare
and `SHARED` forms of an `ARRAY`, `Map`, or `Set` are distinct trait
receivers, may implement the same trait at once, and never fall back
to one another for dispatch, bounds, supertraits, `Convert`,
operators, `Iterator`, or `AS SHARED DYNAMIC Trait` conversion; see
[Traits](traits.md#implementing-traits). Neither a bare nor a
`SHARED` container, and no `SHARED DYNAMIC` value, has a C ABI
mapping. None of them crosses a `FOREIGN` boundary as a parameter or
return, through a type alias or alias chain, as a represented
structure field, inside a callback `Function` type, or in a variadic
tail; each is a plain checker error naming the expanded exact form.
Supported neighboring types are the scalar, `string`, and `pointer`
types, a represented structure, and a callback whose parameters and
return are supported.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    MUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2 END
    IMMUTABLE VALUE VARIABLE copy: ARRAY OF integer = xs

    BIND 10 TO xs AT 0
    xs.push(3)
    print(copy AT 0)
    print(len(copy))

    MUTABLE VALUE VARIABLE shared: SHARED ARRAY OF integer = xs AS SHARED ARRAY OF integer
    IMMUTABLE VALUE VARIABLE alias: SHARED ARRAY OF integer = shared

    BIND 99 TO shared AT 0
    shared.push(4)
    print(alias AT 0)
    print(len(alias))
    print(shared EQUAL ARRAY 99, 2, 3, 4 END)
END FUNCTION main
```

**Results**

```text
1
2
99
4
true
```

## Reference binding

`REFERENCE` is a binding property, not a type. A reference
binding names the same place as its source instead of copying
the value, so mutation through either name is visible through
both. The declared type is the pointee type; there is no
`Reference OF T`, and a reference cannot appear inside another
type such as `Maybe OF REFERENCE Node`.

```freya run
PRIVATE STRUCTURE Counter:
    PUBLIC MUTABLE VALUE FIELD value: integer
END STRUCTURE Counter

PRIVATE FUNCTION bump(IMMUTABLE REFERENCE counter: Counter) RETURNS IMMUTABLE VALUE void:
    BIND counter.value + 1 TO counter.value
END FUNCTION bump

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    MUTABLE VALUE VARIABLE counter: Counter = NEW Counter(value: 41)
    MUTABLE VALUE VARIABLE copy: Counter = counter
    IMMUTABLE REFERENCE VARIABLE alias: Counter = counter

    bump(counter)
    print(alias.value)
    print(copy.value)
    print(alias IDENTICAL TO counter)
    print(alias IDENTICAL TO copy)
END FUNCTION main
```

**Results**

```text
42
41
true
false
```

The rules are explicit:

- `IMMUTABLE REFERENCE VARIABLE name: T = place` aliases a place: a
  `MUTABLE VALUE VARIABLE`, a reference binding or parameter, a
  reference field, or an array element of one. A temporary, a
  literal, a call result, and an immutable binding have no
  place to alias and are rejected.
- A plain reference binding cannot rebind: `BIND other TO alias`
  is an error. `MUTABLE REFERENCE VARIABLE` may rebind, and
  rebinding names a different place; it never copy-assigns
  into the old pointee. Mutation through the alias (field
  assignment, compound assignment, a `MUTABLE VALUE SELF`
  method, a property setter) is always allowed. Mutable
  governs rebinding only.
- Assigning to the original place writes through the shared
  cell, so every alias observes the new value and keeps the
  same identity. Copy-on-write growth through a reference
  alias is likewise observed, unlike a plain array or string
  alias.
- An alias crosses a function boundary only through a
  `REFERENCE` parameter (or `MUTABLE REFERENCE`, which may
  rebind locally without affecting the caller). A plain
  argument copies. A function may also return a reference
  with `RETURNS IMMUTABLE REFERENCE T`; the caller decides whether the
  receiving binding may rebind, and a reference to a local
  escapes safely. The same holds through a function value:
  the `Function` type spells the parameter and return modes,
  so a named or anonymous function with a reference
  signature is a value of that type and a call through it
  passes and returns the same places a direct call would.
- `EQUAL` and `NOT EQUAL` compare place identity when at least one
  operand is a reference place. Identity wins over the `Eq`
  trait and needs no `Eq` implementation. The other operand
  must be a place of the same type; a temporary is rejected.
  Plain value equality is unchanged.
- A field may be declared `PUBLIC IMMUTABLE REFERENCE FIELD next: Maybe OF Node`
  or `PUBLIC MUTABLE REFERENCE FIELD next: Maybe OF Node`. A place
  initializer aliases that place; a temporary initializer
  wraps a fresh cell for every construction. A reference
  field with no initializer is supplied at construction or
  assigned by a direct `BIND` in the constructor; there is
  no wrapped zero cell for an omitted reference field. Copying a structure
  shares its reference fields: this is the one explicit
  exception to copy semantics, and it is what makes linked
  structures and graphs expressible. Rebinding a `MUTABLE
  REFERENCE` field replaces its cell, so aliases of the old
  cell keep naming the old place.
- Pattern bindings (`CASE Some(IMMUTABLE REFERENCE n):`), destructuring
  bindings (`VARIABLE (IMMUTABLE REFERENCE a: Counter, IMMUTABLE VALUE b: integer) =
  pair`), and `FOR IMMUTABLE REFERENCE item: T IN xs:` alias the
  matched place, the tuple element place, and each array
  element place. A match or destructuring on a temporary
  cannot bind references.
- Capturing a reference binding shares its cell; capturing a
  `MUTABLE REFERENCE` binding shares the binding itself, so
  rebinding inside the closure is visible outside.
- Sending a value over a channel is a value context: the
  message is a deep-copy snapshot. Aliasing and cycles inside
  the copied graph are preserved, identity with the sender is
  cut at the thread boundary, and two sends produce
  independent graphs. A literal closure capturing a reference
  in `thread_spawn` is diagnosed, like a mutable capture.
- Reference parameters and returns have no FFI or native
  mapping and are rejected there; a represented structure
  (one declaring `REPRESENTATION`) cannot contain a
  reference field. Passing a reference binding as a
  plain value dereferences and copies, as usual.
- `void`, `pointer`, `Callback`, `Future`, and `Iterator`
  cannot be aliased. A `Task` or `TaskGroup` reference
  binding or parameter borrows the owned value: `is_done`,
  `cancel`, and `group.spawn` borrow through it, consuming
  through a reference parameter or capture is a compile
  error, and a local reference alias names the same place
  as its owner for task ownership. A concrete value cannot convert
  to `SHARED DYNAMIC Trait` with `AS` in reference context; bind
  the dynamic value first, then alias that binding.

## Reference counting and cycle collection

Heap values are reference-counted and released deterministically
when their last reference goes away: at scope exit, on
reassignment, and when a containing array or structure is released. A
long-running program that drops its references runs in bounded
memory. Releasing a deeply nested value does not recurse with its
depth: a chain built iteratively in a loop, however deep, is torn
down on an explicit worklist, with children released in reverse
construction order, so deferred cleanups of suspended generators
held in a container run newest first, exactly as locals release at
a scope exit. Cycle collection walks nested contents the same
way. Copying a deeply nested structure, tuple, or enumeration,
comparing two deeply nested values for equality (including
`assert_eq` and `assert_ne`, whose comparison is not
depth-capped; only their failure display is truncated), and
deep-copying a value across a thread boundary - channel send and
receive, thread entry captures, and join results, including
disposing of a queued message nobody receives - and hashing a
deeply nested map key or set element likewise run on
explicit worklists with no depth limit. Hash values are
unchanged: tuple fields hash left to right, and a key hashes
exactly as it did at shallow depth. Sharing, identity, and
cycles inside a compared or copied graph are preserved exactly
as at shallow depth. The worklists are runtime scratch bounded
by the nesting depth being walked; they are not charged to an
embedding memory cap, so a walk already in progress always
completes, and they grow only through the ordinary fatal
out-of-memory path. The copies themselves allocate through the
ordinary heap paths and are charged as usual.

Reference cycles are collected automatically. A cycle is
constructible, for example a `STRUCTURE Node` with an `items: SHARED ARRAY OF Node`
field stored into its own array; when the last external reference
to such a cycle goes away, the cycle collector reclaims it without
user action. A cycle that is still reachable is never collected,
including cycles reachable from mid-expression temporaries, native
JIT frames, closure environments, and suspended generator locals.
Collection runs under allocation pressure (when 256 possible cycle
roots are pending, or after 4096 heap allocations with roots
pending) and once at program exit. Acyclic values are still
released deterministically at their last reference, without waiting
for collection. There are no weak references; none are needed for
correctness.

```freya run
PRIVATE STRUCTURE Node:
    PUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node
    PUBLIC MUTABLE VALUE FIELD value: integer
END STRUCTURE Node

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    MUTABLE VALUE VARIABLE total: integer = 0

    FOR IMMUTABLE VALUE i: integer IN 0..1000:
        MUTABLE VALUE VARIABLE nodes: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: i) END AS SHARED ARRAY OF Node

        BIND nodes TO nodes AT 0.items
        BIND total + nodes AT 0.items AT 0.value TO total
    END

    print(total)
END FUNCTION main
```

**Results**

```text
499500
```

Reference counting and cycle collection are per-thread and
non-atomic. Each OS thread owns an isolated heap; values cross
threads only as deep copies, so no count is ever shared. The
exceptions are channels, whose synchronized queue is shared by
design, `pointer` values, which cross as raw addresses inside
the unsafe boundary, and string literals, which live in the
compiled program's constant pool shared by every thread: at
the first `thread_spawn` the literals become immortal, their
counts are never touched again, and they live until process
exit, bounded by the program's literal bytes. A program that
never spawns a thread frees its literals with the compiled
program as usual. Generators and futures suspend and resume
cooperatively on their owning thread and share this model:
a suspended future's locals are part of the heap graph, cycles
through waiters are collected, and dropping a suspended
generator or future runs its deferred cleanups and releases its
locals deterministically when the last reference goes away. A
generator or future reachable only through a reference cycle
runs its cleanups when the cycle is collected, which happens at
allocation points and at program shutdown; the exact collection
point inside a run is not part of the language contract. See
[Threads and channels](../guide/threads-and-channels.md).

The ownership discipline at the bytecode level is specified in
[Bytecode reference](../advanced/bytecode.md#machine-model), and
the JIT frame rules in [Baseline JIT](../advanced/jit.md).

---

Previous: [Modules](modules.md) | Next: [Errors and diagnostics](errors.md)
