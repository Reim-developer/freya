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
import "std/collections.frey" as collections

function main() -> void:
    var heap: collections.Heap<int> = collections.heap_new<int>()
    heap.push<int>(3)
    heap.push<int>(9)
    print(heap.pop<int>().unwrap_or(0))
end
# output:
# 9
```

Generic functions and methods take explicit type arguments, as
everywhere in Freya: `heap.push<int>(3)`, not `heap.push(3)`.

## Resolution

`import "std/<name>.frey"` searches, in order:

1. `$FREYA_STD/<name>.frey`
2. The Bazel runfiles tree (`$RUNFILES_DIR` under `bazel run`,
   `$TEST_SRCDIR/$TEST_WORKSPACE` under `bazel test`), where the
   `std/` files are declared data of the binary
3. `<exe-dir>/std/<name>.frey` (a `std/` directory next to the
   binary)
4. `<exe-dir>/../std/<name>.frey` (a binary one level below a
   source checkout)
5. `<exe-dir>/../share/freya/std/<name>.frey` (the installed
   layout: `bin/freya` with `share/freya/std/`, which is what
   the `//:dist` distribution archive contains)
6. `<exe-dir>/freya.runfiles/_main/std/<name>.frey` (the binary
   in `bazel-bin/`, invoked directly)
7. `./std/<name>.frey` relative to the working directory

The first candidate that exists wins. The part after `std/` must
stay inside the std directory: empty, `.`, and `..` components are
an error, and a missing module is an error naming the searched
locations, never a silent fallback to a relative file. Ordinary
imports stay relative to the importing file.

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
| [std/reflect](reflect.md) | Controlled reflection: type registry, lookup by name, dyn calls, JSON serialization |
| [std/path](path.md) | Lexical path utilities; no function touches the filesystem |
| [std/random](random.md) | Shuffle, choice, sample, and boolean over the seeded generator |
| [std/time](time.md) | Duration formatting and elapsed time |
| [std/testing](testing.md) | Legacy harness helpers; new tests use native test blocks |

---

Previous: [Builtins](../reference/builtins.md) | Next: [The native std namespace](native.md)
