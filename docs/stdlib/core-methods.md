# Core methods

Core methods are builtin methods on builtin types. They need no
import. Method resolution order is inherent implement method, then trait
method, then core method, then a structure field holding a function
value.

## Maybe and Result

| Method | Result | Meaning |
| --- | --- | --- |
| `is_some()` / `is_none()` | `boolean` | Whether a `Maybe` holds a value. |
| `is_success()` / `is_failure()` | `boolean` | Whether a `Result` holds a value. |
| `value_or(default)` | `T` | The value, or the default. |
| `map(Function(IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE U)` | `Maybe OF U` / `Result OF U AND E` | Transform the value when present. |
| `and_then(Function(IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE Maybe OF U)` | `Maybe OF U` | Chain a fallible step. |
| `and_then(Function(IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE Result OF U AND E)` | `Result OF U AND E` | Chain a fallible step. |

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE parsed: Result OF integer AND string = "42".parse_integer()

    print(parsed.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer THEN n + 1).value_or(0))
    print(parsed.and_then(ANONYMOUS FUNCTION (IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE Result OF integer AND string THEN
        CHOOSE Success(n) WHEN n GREATER THAN 0 OTHERWISE Failure("not positive")).is_success())

    IMMUTABLE VALUE VARIABLE maybe: Maybe OF integer = Some(41)
    IMMUTABLE VALUE VARIABLE present: integer = maybe OTHERWISE ABSENT

    print(present + 1)
    print(maybe.is_some())
END FUNCTION main
```

**Results**

```text
43
true
42
true
```

There is no `unwrap` or `expect` core method. Propagation is
`expr OTHERWISE ERROR` for `Result` and `expr OTHERWISE ABSENT`
for `Maybe`; the manual panic path is a match arm such as
`CASE Failure(IMMUTABLE VALUE error) THEN panic(error)`. Further combinators are in
[std/maybe](maybe.md) and [std/result](result.md).

## Arrays

| Method | Meaning |
| --- | --- |
| `push(value)` | Append. A bare receiver place is written back; a `SHARED ARRAY` receiver grows its shell. |
| `pop() RETURNS IMMUTABLE VALUE Maybe OF T` | Remove and return the last element; `None` when empty. |
| `insert(index, value)` | Insert at `index`; out of range is a runtime error. |
| `remove(index) RETURNS IMMUTABLE VALUE Maybe OF T` | Remove and return the element; `None` out of range. |
| `contains(value) RETURNS IMMUTABLE VALUE boolean` | Membership by contents equality. |
| `sort()` | Stable sort for `integer`, `float`, or `string` elements. Returns the receiver array for chaining. |
| `sort(Function(IMMUTABLE VALUE T, IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE integer)` | Stable sort with a comparator returning negative, zero, or positive. The comparator must not mutate the array being sorted; the attempt is a runtime error and the array keeps its pre-sort contents. |
| `reverse()` | Reverse. Returns the receiver form for chaining. |
| `clear()` | Remove every element. |
| `clone() RETURNS IMMUTABLE VALUE ARRAY OF T` | Bare shallow clone, from either form. |
| `share() RETURNS IMMUTABLE VALUE SHARED ARRAY OF T` | The `SHARED` form; aliases the receiver when already shared. |
| `join(separator) RETURNS IMMUTABLE VALUE string` | Join a `ARRAY OF string` with a separator. |

The mutating methods (`push`, `pop`, `insert`, `remove`, `sort`,
`reverse`, `clear`) on a bare array require an assignable receiver
place and write the updated spine back to it, so no other binding
observes the mutation (copy-on-write: in-place growth only when the
receiver spine is provably unshared). On a `SHARED ARRAY` the same
methods mutate the shell through any binding, and every alias
observes the change. Sorting is stable: equal elements keep their
original order. A comparator that mutates the array being sorted,
through a `SHARED` alias, a captured or reference binding, or a
field or index place, is a runtime error naming the sort
comparator mutation; the attempted mutation does not happen, the
sort installs nothing, and the array keeps its pre-sort contents.
Mutating or sorting a different array inside the comparator,
including a bare copy of the sorted array, is unaffected.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    MUTABLE VALUE VARIABLE words: ARRAY OF string = ARRAY "pear", "apple", "fig" END

    print(words.sort().join(", "))
    words.push("kiwi")
    print(words.pop().value_or("none"))
    words.insert(0, "plum")
    print(words AT 0)
    print(words.remove(10).is_none())
    print(words.contains("fig"))

    MUTABLE VALUE VARIABLE numbers: ARRAY OF integer = ARRAY 3, 1, 2 END

    print(numbers.sort(ANONYMOUS FUNCTION (IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer THEN b - a) AT 0)
    print(numbers.reverse() AT 0)
END FUNCTION main
```

**Results**

```text
apple, fig, pear
kiwi
plum
true
true
3
1
```

## Strings

Codepoint semantics throughout.

| Method | Meaning |
| --- | --- |
| `split(separator) RETURNS IMMUTABLE VALUE ARRAY OF string` | Split on a separator. Splitting on an empty separator yields one-codepoint strings, and the empty string split on an empty separator yields an empty array; otherwise empty parts are kept, so `EMPTY STRING.split(",")` is one empty string. |
| `trim() RETURNS IMMUTABLE VALUE string` | Remove Unicode whitespace (the White_Space property): U+0009..U+000D, U+0020, U+0085, U+00A0, U+1680, U+2000..U+200A, U+2028, U+2029, U+202F, U+205F, and U+3000. |
| `starts_with(prefix)`, `ends_with(suffix)`, `contains(needle)` | `boolean` tests. |
| `replace(old, NEW) RETURNS IMMUTABLE VALUE string` | Replace occurrences. Replacing an empty needle returns the original string. |
| `upper()`, `lower()` | Full Unicode case mapping (the locale-independent Default Case Conversion, Unicode 18.0.0 via utf8proc). Mappings may change the codepoint count: sharp s uppercases to `SS`, U+0130 lowercases to `i` plus combining dot above, and word-final sigma lowercases to the final form. Locale rules (such as Turkish dotted I) are not applied, so `I` lowercases to `i`. |
| `byte_len() RETURNS IMMUTABLE VALUE integer`, `bytes() RETURNS IMMUTABLE VALUE ARRAY OF integer`, `byte_at(index) RETURNS IMMUTABLE VALUE integer`, `characters() RETURNS IMMUTABLE VALUE ARRAY OF character` | Explicit byte and codepoint access. |
| `parse_integer() RETURNS IMMUTABLE VALUE Result OF integer AND string` | Strict whole-string parse. |
| `parse_i32()`, `parse_u32()`, `parse_u64()` | Sized integer parses returning `Result`. |
| `parse_float()`, `parse_f32()` | Float parses returning `Result`. |

Parsing is strict and whole-string: surrounding spaces, trailing
characters, overflow, and non-finite float spellings such as `nan`
are `Failure` values, never runtime errors. The error names the input
(bounded to the first 32 bytes, with a byte count when truncated)
and the reason: `invalid integer '42x': unexpected character 'x' at
byte 2`, `invalid integer '': input is empty`, or `invalid float
'1e999': value is out of range for float`.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print("a,b,c".split(",") AT 1)
    print("  freya  ".trim().upper())
    print("hello".replace("l", "L"))
    print("42".parse_integer().value_or(0))
    print(" 42".parse_integer().is_failure())
    print("2.5".parse_float().value_or(0.0))
END FUNCTION main
```

**Results**

```text
b
FREYA
heLLo
42
true
2.5
```

## Maps and sets

Map methods: `get(key) RETURNS IMMUTABLE VALUE Maybe OF V`, `get_or(key, default)
RETURNS IMMUTABLE VALUE V` (the stored value, or the default when the key is absent;
the lookup happens before the default expression evaluates, and the
default evaluates whether or not the key is present, exactly as in
`get(key).value_or(default)`), `insert(key, value) RETURNS IMMUTABLE VALUE Maybe OF V` (the previous value), `remove(key) RETURNS IMMUTABLE VALUE Maybe OF V`,
`contains(key) RETURNS IMMUTABLE VALUE boolean` (also spelled `contains_key`),
`keys() RETURNS IMMUTABLE VALUE ARRAY OF K`, `values() RETURNS IMMUTABLE VALUE ARRAY OF V`, `entries() RETURNS IMMUTABLE VALUE ARRAY OF (K, V)`,
`is_empty() RETURNS IMMUTABLE VALUE boolean`, and `clear()`. Indexing `m AT key` returns the
value and is a runtime error when the key is absent.

Set methods: `add(x) RETURNS IMMUTABLE VALUE boolean` (whether it was newly inserted),
`remove(x) RETURNS IMMUTABLE VALUE boolean`, `contains(x) RETURNS IMMUTABLE VALUE boolean`, `elements() RETURNS IMMUTABLE VALUE ARRAY OF T`,
`is_empty()`, and `clear()`. `len` counts entries, and `key IN map`
and `element in set` test membership.

Iteration is in insertion order: `FOR`, adapters, `keys()`,
`values()`, `entries()`, and `elements()` all observe the order
entries were first inserted. Inserting an existing key replaces its
value without moving it; removing and re-inserting a key appends it
at the end. Duplicate keys or elements in a literal follow the same
rule: the last value wins at the first position. Iteration and
adapters run over a snapshot taken at loop or adapter start,
unless the exact bare or `SHARED` form implements
`Iterator OF Item`: then `FOR` and adapters call that
implement and iterate `Item` values instead.

Bare collections are values: `insert`, `remove`, `add`, and `clear`
write the updated spine back to the receiver place, and no other
binding observes the change. `SHARED Map` and `SHARED Set` alias one
shell: the same methods mutate the shell through any binding, and
every alias observes the change. `clone()` returns the bare form
and `share()` returns the `SHARED` form. Equality is by contents,
order-insensitive, and compares across forms.
Collections have no ordering and cannot be printed. `get`,
`contains`, and `insert` are average O(1), insert amortized;
`remove` is O(n) because entries shift to preserve order; `keys`,
`values`, `entries`, and `elements` are O(n) snapshots. Hashing is
deterministic with a fixed seed, so iteration order never depends
on hash values; hash-flooding resistance is not claimed.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    MUTABLE VALUE VARIABLE scores: Map OF string TO integer = Map OF string TO integer { "b": 2, "a": 1 }

    print(scores.get_or("z", 7))
    print(scores.insert("b", 20).value_or(0))
    print(scores AT "b")
    print(scores.keys() AT 0)
    print(scores.contains_key("a"))

    MUTABLE VALUE VARIABLE seen: Set OF integer = Set OF integer { 3, 1, 3 }

    print(len(seen))
    print(seen.add(1))
    print(seen.add(2))
    print(seen.elements() AT 0)
END FUNCTION main
```

**Results**

```text
7
2
20
b
true
2
false
true
3
```

## Iterator adapters

Adapters are methods on arrays, strings, ranges, maps, sets,
`Iterator OF T`, and user iterators. An inherent or trait
method of the same name wins over a core method, adapters
included, by the method resolution order in
[Declarations](../reference/declarations.md#implement-blocks-and-methods).
A container whose exact
bare or `SHARED` form implements `Iterator OF Item` adapts
through that implement, with `Item` as the element type; the
adapter owns the receiver value, so a bare source binding does
not advance and a `SHARED` source drains through its shell.
Without an implement, map adapters iterate `(K, V)` entry
tuples and set adapters iterate elements, both over a snapshot
taken when the adapter is created. The transforming
adapters are lazy: they build an `Iterator OF T` value and run no
user code until a terminal operation or `FOR` pulls elements.
Adapter element types are inferred from the receiver and the closure
types; there are no explicit type arguments on adapters.

| Method | Result | Meaning |
| --- | --- | --- |
| `map(Function(IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE U)` | `Iterator OF U` | Apply the function per element. |
| `filter(Function(IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE boolean)` | `Iterator OF T` | Keep elements passing the predicate. |
| `take(integer)` | `Iterator OF T` | At most that many elements; a negative count yields none. |
| `skip(integer)` | `Iterator OF T` | Drop that many elements; a negative count drops none. |
| `enumerate()` | `Iterator OF (Pair OF integer AND T)` | Pair each element with its index from 0. |
| `zip(iterable)` | `Iterator OF (Pair OF T AND U)` | Pair elements; stops at the shorter side. |
| `collect()` | `ARRAY OF T` | Consume into a new array. |
| `count()` | `integer` | Consume and count. |
| `sum()` | `integer` or `float` | Consume and add; element type must be numeric. |
| `any(Function(IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE boolean)` | `boolean` | Short-circuits on the first true. |
| `all(Function(IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE boolean)` | `boolean` | Short-circuits on the first false. |
| `find(Function(IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE boolean)` | `Maybe OF T` | First matching element, short-circuiting. |
| `for_each(Function(IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE void)` | `void` | Call per element. |
| `fold(init, Function(IMMUTABLE VALUE A, IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE A)` | `A` | Left fold with an explicit initial value; `reduce` is an alias with the same signature. |

Laziness is observable: the `map` function is not called until
consumption, and `take` on an infinite user iterator terminates. An
`Iterator OF T` value is a shared cursor. Source capture follows
`FOR`: an array or string source and its length are captured when
the adapter is built, elements are read live by index, and
reassigning the source variable does not affect the adapter. A
user-iterator source is copied into the adapter; advancing the
adapter does not write back to the original variable or place,
unlike direct `FOR` over a named or place iterator.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(ARRAY 1, 2, 3, 4 END.filter(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE boolean THEN x % 2 EQUAL 0).collect() AT 1)
    print((0..10).skip(8).count())
    print(ARRAY 5, 6, 7 END.find(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE boolean THEN x GREATER THAN 5).value_or(0))
    print(ARRAY 1, 2, 3 END.any(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE boolean THEN x EQUAL 2))
    print(ARRAY 1, 2, 3 END.all(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE boolean THEN x GREATER THAN 0))
END FUNCTION main
```

**Results**

```text
4
2
6
true
true
```

## Sized numerics

Integer values have `wrapping_add(other)`, `wrapping_sub(other)`,
and `wrapping_mul(other)` methods reducing modulo 2^width, the
explicit alternative to checked arithmetic.

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE biggest: u64 = 18446744073709551615u64

    print(biggest.wrapping_add(1u64))
    print("42".parse_u32().value_or(0u32))
END FUNCTION main
```

**Results**

```text
0
42
```

## Futures, tasks, channels, and join handles

| Method | Type | Semantics |
| --- | --- | --- |
| `future.is_done()` | `boolean` | Completed, failed, or cancelled. |
| `task.is_done()` | `boolean` | As `future.is_done()`. Borrows the task; does not consume it. |
| `task.cancel()` | `boolean` | Requests cooperative cancellation; `FALSE` when already done or already requested. Borrows the task; the task still needs an `AWAIT` or a `detach_task`. |
| `group.spawn(future)` | `Task OF T` | Registers the future with a `TaskGroup` and returns its must-use task handle. Borrows the group; spawning after the group was joined, detached, or transferred is a compile error. |
| `group.join()` | `Future OF void` | Consumes the `TaskGroup`; awaiting it waits for every spawned task to settle and propagates the first failure by completion order after cancelling the remaining tasks. |
| `channel.send(value)` | `boolean` | Deep-copies the value into the queue, blocking while a bounded queue is full or, on a rendezvous channel, until a receiver takes it; `FALSE` when closed. |
| `channel.recv()` | `Maybe OF T` | Blocks for the next message; `None` when closed and drained. |
| `channel.try_recv()` | `Maybe OF T` | Never blocks; `None` when empty or closed and drained. |
| `channel.close()` | `void` | Closes the channel and wakes every waiter; queued messages still drain. |
| `channel.is_closed()` | `boolean` | Whether `close` has run. |
| `handle.join()` | `Result OF T AND string` | Waits for the thread; `Failure` carries its error, a second join, or its `exit` code. |

See [Asynchronous and await](../guide/asynchronous.md) and
[Threads and channels](../guide/threads-and-channels.md).

---

Previous: [Language builtins in std](builtins.md) | Next: [std/collections](collections.md)
