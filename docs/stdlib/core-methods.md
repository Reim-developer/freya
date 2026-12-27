# Core methods

Core methods are builtin methods on builtin types. They need no
import. Method resolution order is inherent implement method, then trait
method, then core method, then a structure field holding a function
value.

## Option and Result

| Method | Result | Meaning |
| --- | --- | --- |
| `is_some()` / `is_none()` | `boolean` | Whether an `Option` holds a value. |
| `is_success()` / `is_failure()` | `boolean` | Whether a `Result` holds a value. |
| `value_or(default)` | `T` | The value, or the default. |
| `map(Function(T) returns U)` | `Option<U>` / `Result<U, E>` | Transform the value when present. |
| `and_then(Function(T) returns Option<U>)` | `Option<U>` | Chain a fallible step. |
| `and_then(Function(T) returns Result<U, E>)` | `Result<U, E>` | Chain a fallible step. |

```freya run
private function main() returns void:
    variable parsed: Result<integer, string> = "42".parse_integer()
    print(parsed.map(anonymous function (n: integer) returns integer => n + 1).value_or(0))
    print(parsed.and_then(anonymous function (n: integer) returns Result<integer, string> =>
        n > 0 ? Success(n) : Failure("not positive")).is_success())
    variable maybe: Option<integer> = Some(41)
    variable present: integer = maybe otherwise absent
    print(present + 1)
    print(maybe.is_some())
end
// output:
// 43
// true
// 42
// true
```

There is no `unwrap` or `expect` core method. Propagation is
`expr otherwise error` for `Result` and `expr otherwise absent`
for `Option`; the manual panic path is a match arm such as
`case Failure(error) => panic(error)`. Further combinators are in
[std/option](option.md) and [std/result](result.md).

## Arrays

| Method | Meaning |
| --- | --- |
| `push(value)` | Append. Requires a `variable` receiver; writes back a new array. |
| `pop() returns Option<T>` | Remove and return the last element; `None` when empty. |
| `insert(index, value)` | Insert at `index`; out of range is a runtime error. |
| `remove(index) returns Option<T>` | Remove and return the element; `None` out of range. |
| `contains(value) returns boolean` | Membership for scalar elements. |
| `sort()` | Stable sort for `integer`, `float`, or `string` elements. Returns the receiver array for chaining. |
| `sort(Function(T, T) returns integer)` | Stable sort with a comparator returning negative, zero, or positive. |
| `reverse()` | Reverse in write-back form. Returns the receiver array for chaining. |
| `join(separator) returns string` | Join a `string[]` with a separator. |

The mutating methods (`push`, `pop`, `insert`, `remove`, `sort`,
`reverse`) require a mutable variable receiver and write the result back
to it, so other aliases of the old array do not observe the mutation
(copy-on-write: in-place growth only when the receiver is provably
unaliased). Sorting is stable: equal elements keep their original order.

```freya run
private function main() returns void:
    mutable variable words: string[] = ["pear", "apple", "fig"]
    print(words.sort().join(", "))
    words.push("kiwi")
    print(words.pop().value_or("none"))
    words.insert(0, "plum")
    print(words[0])
    print(words.remove(10).is_none())
    print(words.contains("fig"))
    mutable variable numbers: integer[] = [3, 1, 2]
    print(numbers.sort(anonymous function (a: integer, b: integer) returns integer => b - a)[0])
    print(numbers.reverse()[0])
end
// output:
// apple, fig, pear
// kiwi
// plum
// true
// true
// 3
// 1
```

## Strings

Codepoint semantics throughout.

| Method | Meaning |
| --- | --- |
| `split(separator) returns string[]` | Split on a separator. Splitting on an empty separator yields one-codepoint strings, and the empty string split on an empty separator yields an empty array; otherwise empty parts are kept, so `"".split(",")` is one empty string. |
| `trim() returns string` | Remove Unicode whitespace (the White_Space property): U+0009..U+000D, U+0020, U+0085, U+00A0, U+1680, U+2000..U+200A, U+2028, U+2029, U+202F, U+205F, and U+3000. |
| `starts_with(prefix)`, `ends_with(suffix)`, `contains(needle)` | `boolean` tests. |
| `replace(old, new) returns string` | Replace occurrences. Replacing an empty needle returns the original string. |
| `upper()`, `lower()` | Full Unicode case mapping (the locale-independent Default Case Conversion, Unicode 18.0.0 via utf8proc). Mappings may change the codepoint count: sharp s uppercases to `SS`, U+0130 lowercases to `i` plus combining dot above, and word-final sigma lowercases to the final form. Locale rules (such as Turkish dotted I) are not applied, so `I` lowercases to `i`. |
| `byte_len() returns integer`, `bytes() returns integer[]`, `byte_at(index) returns integer`, `characters() returns character[]` | Explicit byte and codepoint access. |
| `parse_integer() returns Result<integer, string>` | Strict whole-string parse. |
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
private function main() returns void:
    print("a,b,c".split(",")[1])
    print("  freya  ".trim().upper())
    print("hello".replace("l", "L"))
    print("42".parse_integer().value_or(0))
    print(" 42".parse_integer().is_failure())
    print("2.5".parse_float().value_or(0.0))
end
// output:
// b
// FREYA
// heLLo
// 42
// true
// 2.5
```

## Maps and sets

Map methods: `get(key) returns Option<V>`, `insert(key, value) returns
Option<V>` (the previous value), `remove(key) returns Option<V>`,
`contains(key) returns boolean` (also spelled `contains_key`),
`keys() returns K[]`, `values() returns V[]`, `entries() returns (K, V)[]`,
`is_empty() returns boolean`, and `clear()`. Indexing `m[key]` returns the
value and is a runtime error when the key is absent.

Set methods: `add(x) returns boolean` (whether it was newly inserted),
`remove(x) returns boolean`, `contains(x) returns boolean`, `elements() returns T[]`,
`is_empty()`, and `clear()`. `len` counts entries, and `key in map`
and `element in set` test membership.

Iteration is in insertion order: `for`, adapters, `keys()`,
`values()`, `entries()`, and `elements()` all observe the order
entries were first inserted. Inserting an existing key replaces its
value without moving it; removing and re-inserting a key appends it
at the end. Duplicate keys or elements in a literal follow the same
rule: the last value wins at the first position. Iteration and
adapters run over a snapshot taken at loop or adapter start.

Collections are shared mutable references: `insert`, `remove`,
`add`, and `clear` mutate in place, aliases observe the change, and
no `variable` receiver is required. Equality is order-insensitive.
Collections have no ordering and cannot be printed. `get`,
`contains`, and `insert` are average O(1), insert amortized;
`remove` is O(n) because entries shift to preserve order; `keys`,
`values`, `entries`, and `elements` are O(n) snapshots. Hashing is
deterministic with a fixed seed, so iteration order never depends
on hash values; hash-flooding resistance is not claimed.

```freya run
private function main() returns void:
    variable scores: Map<string, integer> = Map<string, integer> { "b": 2, "a": 1 }
    print(scores.insert("b", 20).value_or(0))
    print(scores["b"])
    print(scores.keys()[0])
    print(scores.contains_key("a"))
    variable seen: Set<integer> = Set<integer> { 3, 1, 3 }
    print(len(seen))
    print(seen.add(1))
    print(seen.add(2))
    print(seen.elements()[0])
end
// output:
// 2
// 20
// b
// true
// 2
// false
// true
// 3
```

## Iterator adapters

Adapters are methods on arrays, strings, ranges, maps, sets,
`Iterator<T>`, and user iterators. Map adapters iterate `(K, V)`
entry tuples and set adapters iterate elements, both over a
snapshot taken when the adapter is created. The transforming
adapters are lazy: they build an `Iterator<T>` value and run no
user code until a terminal operation or `for` pulls elements.
Adapter element types are inferred from the receiver and the closure
types; there are no explicit type arguments on adapters.

| Method | Result | Meaning |
| --- | --- | --- |
| `map(Function(T) returns U)` | `Iterator<U>` | Apply the function per element. |
| `filter(Function(T) returns boolean)` | `Iterator<T>` | Keep elements passing the predicate. |
| `take(integer)` | `Iterator<T>` | At most that many elements; a negative count yields none. |
| `skip(integer)` | `Iterator<T>` | Drop that many elements; a negative count drops none. |
| `enumerate()` | `Iterator<Pair<integer, T>>` | Pair each element with its index from 0. |
| `zip(iterable)` | `Iterator<Pair<T, U>>` | Pair elements; stops at the shorter side. |
| `collect()` | `T[]` | Consume into a new array. |
| `count()` | `integer` | Consume and count. |
| `sum()` | `integer` or `float` | Consume and add; element type must be numeric. |
| `any(Function(T) returns boolean)` | `boolean` | Short-circuits on the first true. |
| `all(Function(T) returns boolean)` | `boolean` | Short-circuits on the first false. |
| `find(Function(T) returns boolean)` | `Option<T>` | First matching element, short-circuiting. |
| `for_each(Function(T) returns void)` | `void` | Call per element. |
| `fold(init, Function(A, T) returns A)` | `A` | Left fold with an explicit initial value; `reduce` is an alias with the same signature. |

Laziness is observable: the `map` function is not called until
consumption, and `take` on an infinite user iterator terminates. An
`Iterator<T>` value is a shared cursor. Source capture follows
`for`: an array or string source and its length are captured when
the adapter is built, elements are read live by index, and
reassigning the source variable does not affect the adapter. A
user-iterator source is copied into the adapter; advancing the
adapter does not write back to the original variable, unlike direct
`for` over a named iterator.

```freya run
private function main() returns void:
    print([1, 2, 3, 4].filter(anonymous function (x: integer) returns boolean => x % 2 == 0).collect()[1])
    print((0..10).skip(8).count())
    print([5, 6, 7].find(anonymous function (x: integer) returns boolean => x > 5).value_or(0))
    print([1, 2, 3].any(anonymous function (x: integer) returns boolean => x == 2))
    print([1, 2, 3].all(anonymous function (x: integer) returns boolean => x > 0))
end
// output:
// 4
// 2
// 6
// true
// true
```

## Sized numerics

Integer values have `wrapping_add(other)`, `wrapping_sub(other)`,
and `wrapping_mul(other)` methods reducing modulo 2^width, the
explicit alternative to checked arithmetic.

```freya run
private function main() returns void:
    variable biggest: u64 = 18446744073709551615u64
    print(biggest.wrapping_add(1u64))
    print("42".parse_u32().value_or(0u32))
end
// output:
// 0
// 42
```

## Futures, tasks, channels, and join handles

| Method | Type | Semantics |
| --- | --- | --- |
| `future.is_done()` | `boolean` | Completed, failed, or cancelled. |
| `task.is_done()` | `boolean` | As `future.is_done()`. |
| `task.cancel()` | `boolean` | Requests cooperative cancellation; `false` when already done or already requested. |
| `channel.send(value)` | `boolean` | Deep-copies the value into the queue, blocking while a bounded queue is full or, on a rendezvous channel, until a receiver takes it; `false` when closed. |
| `channel.recv()` | `Option<T>` | Blocks for the next message; `None` when closed and drained. |
| `channel.try_recv()` | `Option<T>` | Never blocks; `None` when empty or closed and drained. |
| `channel.close()` | `void` | Closes the channel and wakes every waiter; queued messages still drain. |
| `channel.is_closed()` | `boolean` | Whether `close` has run. |
| `handle.join()` | `Result<T, string>` | Waits for the thread; `Failure` carries its error, a second join, or its `exit` code. |

See [Asynchronous and await](../guide/asynchronous.md) and
[Threads and channels](../guide/threads-and-channels.md).

---

Previous: [Language builtins in std](builtins.md) | Next: [std/collections](collections.md)
