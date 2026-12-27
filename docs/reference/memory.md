# Memory and sharing

## Copy and share

Structures, classes, enumerations, and tuples copy by value on assignment,
argument passing, and return: a class value is a structure value, so
mutating a copy through a `mutable variable self` method or a property
setter does not affect the original, apart from shared fields inside it.
Scalars are values. Arrays, strings, maps, sets, trait objects (`dynamic
Trait`), closure environments, iterator adapter and generator state, and
captured `mutable variable` cells are shared references: assigning one
binds another name to the same heap value. Copying a `dynamic` value aliases
the same concrete value, so a `mutable variable self` trait method call
through one alias is visible through every alias; this is the shared,
dynamically dispatched form of a structure or class value. See
[Classes](classes.md) and [Traits](traits.md#trait-objects-dynamic-trait).

Mutation rules differ by type, and the difference is explicit:

- Array mutating methods (`push`, `pop`, `insert`, `remove`,
  `sort`, `reverse`) require a `variable` receiver and write the
  result back to it. Other aliases of the old array do not
  observe the mutation: growth is copy-on-write, mutating in
  place only when the receiver is provably unaliased, so
  builder loops (`xs.push(x)`, `s += x`) grow geometrically
  instead of copying per step. Element assignment `xs[i] = value` writes
  through the shared array and aliases do observe it.
- Map and set methods (`insert`, `remove`, `add`, `clear`) mutate
  in place. Aliases observe the change and no `variable` receiver is
  required.
- - A `mutable variable self` method mutates a copy and writes it back
  to the receiver variable on return. Through a `dynamic` value the
  write-back lands in the shared concrete value, so every alias observes
  it.
- - A captured `mutable variable` is a shared cell; a captured immutable
  binding is a copy made at closure creation (for heap values, a
  retained reference to the same array or string).

```freya run
private function main() returns void:
    mutable variable xs: integer[] = [1, 2]
    variable alias: integer[] = xs
    xs[0] = 10
    print(alias[0])
    xs.push(3)
    print(len(xs))
    print(len(alias))
    variable scores: Map<string, integer> = Map<string, integer> { "a": 1 }
    variable same: Map<string, integer> = scores
    scores.insert("b", 2)
    print(len(same))
end
// output:
// 10
// 3
// 2
// 2
```


## Reference binding

`reference` is a binding property, not a type. A reference
binding names the same place as its source instead of copying
the value, so mutation through either name is visible through
both. The declared type is the pointee type; there is no
`Reference<T>`, and a reference cannot appear inside another
type such as `Option<reference Node>`.

```freya run
private structure Counter:
    public field value: integer
end

private function bump(reference counter: Counter) returns void:
    counter.value += 1
end

private function main() returns void:
    mutable variable counter: Counter = new Counter(value: 41)
    mutable variable copy: Counter = counter
    reference variable alias: Counter = counter
    bump(counter)
    print(alias.value)
    print(copy.value)
    print(alias == counter)
    print(alias == copy)
end
// output:
// 42
// 41
// true
// false
```

The rules are explicit:

- `reference variable name: T = place` aliases a place: a
  `mutable variable`, a reference binding or parameter, a
  reference field, or an array element of one. A temporary, a
  literal, a call result, and an immutable binding have no
  place to alias and are rejected.
- A plain reference binding cannot rebind: `alias = other`
  is an error. `mutable reference variable` may rebind, and
  rebinding names a different place; it never copy-assigns
  into the old pointee. Mutation through the alias (field
  assignment, compound assignment, a `mutable variable self`
  method, a property setter) is always allowed. Mutable
  governs rebinding only.
- Assigning to the original place writes through the shared
  cell, so every alias observes the new value and keeps the
  same identity. Copy-on-write growth through a reference
  alias is likewise observed, unlike a plain array or string
  alias.
- An alias crosses a function boundary only through a
  `reference` parameter (or `mutable reference`, which may
  rebind locally without affecting the caller). A plain
  argument copies. A function may also return a reference
  with `returns reference T`; the caller decides whether the
  receiving binding may rebind, and a reference to a local
  escapes safely.
- `==` and `!=` compare place identity when at least one
  operand is a reference place. Identity wins over the `Eq`
  trait and needs no `Eq` implementation. The other operand
  must be a place of the same type; a temporary is rejected.
  Plain value equality is unchanged.
- A field may be declared `public reference field next: Option<Node>`
  or `public mutable reference field next: Option<Node>`. A place
  initializer aliases that place; a temporary initializer
  wraps a fresh cell; an omitted reference field takes a
  fresh wrapped zero cell per instance. Copying a structure
  shares its reference fields: this is the one explicit
  exception to copy semantics, and it is what makes linked
  structures and graphs expressible. Rebinding a `mutable
  reference` field replaces its cell, so aliases of the old
  cell keep naming the old place.
- Pattern bindings (`case Some(reference n):`), destructuring
  bindings (`variable (reference a: Counter, b: integer) =
  pair`), and `for reference item: T in xs:` alias the
  matched place, the tuple element place, and each array
  element place. A match or destructuring on a temporary
  cannot bind references.
- Capturing a reference binding shares its cell; capturing a
  `mutable reference` binding shares the binding itself, so
  rebinding inside the closure is visible outside.
- Sending a value over a channel is a value context: the
  message is a deep-copy snapshot. Aliasing and cycles inside
  the copied graph are preserved, identity with the sender is
  cut at the thread boundary, and two sends produce
  independent graphs. A literal closure capturing a reference
  in `thread_spawn` is diagnosed, like a mutable capture.
- Reference parameters and returns have no FFI or native
  mapping and are rejected there; a `repr(c)` structure cannot
  contain a reference field. Passing a reference binding as a
  plain value dereferences and copies, as usual.
- `void`, `pointer`, `Callback`, `Future`, `Task`, and
  `Iterator` cannot be aliased. A concrete value cannot
  coerce to `dynamic Trait` in reference context; bind the
  dynamic value first, then alias that binding.

## Reference counting and cycle collection

Heap values are reference-counted and released deterministically
when their last reference goes away: at scope exit, on
reassignment, and when a containing array or structure is released. A
long-running program that drops its references runs in bounded
memory.

Reference cycles are collected automatically. A cycle is
constructible, for example a `structure Node` with an `items: Node[]`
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
private structure Node:
    public field items: Node[]
    public field value: integer
end

private function main() returns void:
    mutable variable total: integer = 0
    for i: integer in 0..1000:
        mutable variable nodes: Node[] = [new Node(items: [], value: i)]
        nodes[0].items = nodes
        total += nodes[0].items[0].value
    end
    print(total)
end
// output:
// 499500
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
