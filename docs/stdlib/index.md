# Standard library overview

The standard library has two layers.

The native `std` namespace needs no import and holds only host
primitives that cannot be written in Freya: file text read and
write as `Result`, stdin line, argv, env, wall time, sleep, seeded
random, `std.exit`, byte-string conversion, and JSON parse and
stringify over `JsonValue`. It is specified in
[The native std namespace](native.md). Core methods on builtin
types and iterator adapters are specified in
[Core methods](core-methods.md).

Everything else is written in Freya and ships as source modules in
the `std/` directory. Import one with a `std/` path:

```freya run
import "std/collections" as collections

function main() -> void:
    var heap: collections.Heap<int> = collections.heap_new<int>()
    heap.push<int>(3)
    heap.push<int>(9)
    print(heap.pop<int>().unwrap_or(0))
end
// output:
// 9
```

Generic functions and methods take explicit type arguments, as
everywhere in Freya: `heap.push<int>(3)`, not `heap.push(3)`.

## Resolution

`import "std/<name>"` names a standard library module; the
extension is never written. The loader searches, in order:

1. `$FREYA_STD`, when `FREYA_STD` is set
2. the executable directory layouts (`<exe-dir>/std`,
   `<exe-dir>/../std`, and `<exe-dir>/../share/freya/std`, the
   installed layout the `//:dist` distribution archive contains)
3. `./std` relative to the working directory

The first location holding the module wins whole. A module is
`<name>.frey` merged with its typed companion
`<name>.typed.frey` when both exist: the Freya implementation
and the typed declaration of its native hot paths are one
module, so `std/json` exposes the Freya helpers and the native
`parse` and `stringify` together, and `std/https`, which is
only a typed surface over the native client, imports the same
way. A name defined in both files is an error. The part after
`std/` must stay inside the std directory: empty, `.`, and `..`
components are an error, and a missing module is an error
naming the searched locations, never a silent fallback to a
relative file. Ordinary imports stay relative to the importing
file; see [Modules](../reference/modules.md#import-rules).

## Modules

| Module | Contents |
| --- | --- |
| [std/collections](collections.md) | Sorted-array search, `Heap<T: Ord>`, `Deque<T>`, `frequencies`, `group_by` |
| [std/strings](strings.md) | Padding, lines and words, prefix and suffix stripping, truncation |
| [std/math](math.md) | `clamp`, `gcd`, `lcm`, `pow_int`, `factorial`, `is_prime`, statistics |
| [std/option](option.md) | `Option` combinators beyond the core methods |
| [std/result](result.md) | `Result` combinators beyond the core methods |
| [std/iter](iter.md) | Generator helpers and array chunking, windows, uniqueness, partition |
| [std/json](json.md) | `JsonValue` accessors and builders over the native JSON primitives |
| [HTTP and HTTPS](https.md) | Verified HTTPS over mbedTLS, explicit redirect and proxy policy, async fetch |
| [std/reflect](reflect.md) | Controlled reflection: type registry, lookup by name, dyn calls, JSON serialization |
| [std/path](path.md) | Lexical path utilities; no function touches the filesystem |
| [std/random](random.md) | Shuffle, choice, sample, and boolean over the seeded generator |
| [std/time](time.md) | Duration formatting and elapsed time |
| [std/testing](testing.md) | Legacy harness helpers; new tests use native test blocks |

---

Previous: [Builtins](../reference/builtins.md) | Next: [The native std namespace](native.md)
