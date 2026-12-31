# Standard library overview

The `std` namespace needs no import and holds exactly the
language builtins: `args`, `env`, `exit`,
`channel`, and `thread_spawn`. Scheduling and driving tasks
are explicit imports: `spawn_task`, `block_on_task`, `detach_task`,
`detach_group`, and `TaskGroup` from `std::asynchronous`. The list is closed and specified in
[Language builtins in std](builtins.md). Core methods on
builtin types and iterator adapters are specified in
[Core methods](core-methods.md).

Everything else is a module of the builtin `std` crate, so a
program's native surface is visible in its imports. Modules ship
as source in the `std/` directory; algorithms and high-level
API are written in Freya, and native hot paths sit behind the
module's typed surface. Import one by crate and module:

```freya run
FROM std IMPORT collections

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    MUTABLE VALUE VARIABLE heap: collections::Heap OF integer = collections::heap_new OF integer()

    heap.push OF integer(3)
    heap.push OF integer(9)
    print(heap.pop OF integer().value_or(0))
END FUNCTION main
```

**Results**

```text
9
```

Generic functions and methods take explicit type arguments, as
everywhere in Freya: `heap.push OF integer(3)`, not `heap.push(3)`.

## Resolution

`IMPORT std::<name> FROM std` names a standard library
module; no file extension is written. The loader searches,
in order:

1. `$FREYA_STD`, when `FREYA_STD` is set to a non-empty
   value, is the only location searched: a value that
   does not hold the module is an error naming
   `FREYA_STD`, with no fallback to the installed
   library behind it. An empty `FREYA_STD` is treated as
   unset, so exporting `FREYA_STD=` never shadows the
   installed library.
2. Otherwise, the executable directory and its ancestors (three
   levels up), each probed for `std/` and then
   `share/freya/std/`. This covers every shipped layout
   with no configuration: the Windows MSI (executable in
   the install folder, `share/freya/std` beside it), the
   distribution archive and the Linux, macOS, and Homebrew
   installs (`bin/freya` with `share/freya/std` at the
   root), and a source checkout (`std/` above the binary).
3. `./std` relative to the working directory

Without an explicit `FREYA_STD`, the first location
holding the module wins whole. A module is
`<name>.frey` merged with its typed companion
`<name>.typed.frey` when both exist: the Freya implementation
and the typed declaration of its native hot paths are one
module, so `std::json` exposes the Freya helpers and the
native `parse` and `stringify` together, and `std::https`,
which is only a typed surface over the native client,
imports the same way. A name defined in both files is an
error. A missing module is an error naming every root
searched and the `FREYA_STD` state, never a silent fallback
to a file beside the importer. Other crates resolve only
through the tree declared in `build.frey`; see
[Modules](../reference/modules.md#import-rules).

## Modules

| Module | Contents |
| --- | --- |
| [std/collections](collections.md) | Sorted-array search, `Heap`, `Deque`, `frequencies`, `group_by` |
| [std/strings](strings.md) | Padding, lines and words, prefix and suffix stripping, truncation |
| [std/math](math.md) | `clamp`, `gcd`, `lcm`, `pow_integer`, `factorial`, `is_prime`, statistics |
| [std/maybe](maybe.md) | `Maybe` combinators beyond the core methods |
| [std/result](result.md) | `Result` combinators beyond the core methods |
| [std/iter](iter.md) | Generator helpers and array chunking, windows, uniqueness, partition |
| [std/json](json.md) | `parse` and `stringify` over `JsonValue`, accessors and builders |
| [HTTP and HTTPS](https.md) | Verified HTTPS through libcurl on its mbedTLS backend, explicit redirect and proxy policy, asynchronous fetch |
| [std/reflect](reflect.md) | Controlled reflection: type registry, lookup by name, dynamic calls, JSON serialization |
| [std/path](path.md) | Lexical path utilities; no function touches the filesystem |
| [std/random](random.md) | Seeded generator: `seed`, `integer`, shuffle, choice, sample, boolean |
| [std/time](time.md) | Wall clock, sleep, duration formatting, elapsed time |
| [std/fs](fs.md) | File read and write, directory entries, asynchronous file access |
| [std/io](io.md) | Reading stdin lines |
| [std/asynchronous](asynchronous.md) | Timers and channel waits on the event loop |
| [std/ffi](ffi.md) | Raw pointer operations behind unsafe functions |
| [std/env](env.md) | Setting environment variables |
| [std/process](process.md) | Child processes: captured, inherited, and interactive pipes |
| [std/crypto](crypto.md) | SHA-256, HMAC-SHA-256, cryptographic random bytes |
| [std/tcp](tcp.md) | TCP streams and listeners as distinct types |
| [std/typing](typing.md) | `typing::AnyType`, the explicitly unconstrained bound |
| [std/tls](tls.md) | TLS server streams and listeners over mbedTLS, explicit certificate and key |
| [std/testing](testing.md) | Legacy harness helpers; new tests use native test blocks |
| [std/build](build.md) | The declarative build graph a `build.frey` file returns |
| [std/deps](deps.md) | The declarative package manifest a `deps.frey` file returns |

---

Previous: [Builtins](../reference/builtins.md) | Next: [Language builtins in std](builtins.md)
