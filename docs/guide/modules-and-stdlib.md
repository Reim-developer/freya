# Modules and the standard library

## Modules

A program is a sequence of modules. The entry module is the file
named on the command line; it imports other modules with `import`.
Declarations are private by default and `pub` exports them.
Imported declarations are reached through the module alias, so
unqualified names never leak.

This example is two files. First `math.frey`:

```freya file group=guide-modules file=math.frey
pub const ANSWER: int = 42

pub function add(a: int, b: int) -> int:
    return a + b
end

function hidden() -> int:
    return 0
end
```

Then `main.frey`, in the same directory:

```freya run group=guide-modules file=main.frey
import "math" as math

use math.add as sum

function main() -> void:
    print(math.add(1, 2))
    print(sum(3, 4))
    print(math.ANSWER)
end
// output:
// 3
// 7
// 42
```

`use math.add as sum` binds one imported declaration under a local
name. `pub use` also re-exports it, so importers reach it through
this module; re-exporting a private declaration is an error, because
visibility never widens. An import names a module, not a file:
`import "math" as math` and `import "std/strings" as strings`,
with no extension to write and no typed companion to know about;
the loader merges a module's Freya implementation with the typed
declaration of its native surface. Import cycles are an error
naming the cycle. Each module is loaded and checked once, however
many modules import it. The exact rules are in
[Modules](../reference/modules.md).

## The native std namespace

Host primitives that cannot be written in Freya live in the native
`std` namespace, which needs no import: file text read and write as
`Result`, one stdin line, argv, environment, wall time, sleep,
seeded random, `std.exit`, byte-string conversion, and JSON.

```freya run
function main() -> void:
    std.random_seed(42)
    print(std.random_int(1, 100))
    print(len(std.args()))
    match std.env("FREYA_EXAMPLE_UNSET"):
        Some(value):
            print(value)
        end
        None:
            print("unset")
        end
    end
end
// output:
// 1
// 0
// unset
```

Arguments after the script path are available as `std.args()`.
Random is seeded and reproducible: an unseeded program draws the
same sequence on every run. It is not cryptographic. Every native
function is specified in
[The native std namespace](../stdlib/native.md).

## Standard library modules

Everything else is written in Freya and ships as source modules in
the `std/` directory, imported with a `std/` path:

```freya run
import "std/collections" as collections
import "std/strings" as strings
import "std/math" as math
import "std/iter" as iter
import "std/path" as path

function main() -> void:
    var heap: collections.Heap<int> = collections.heap_new<int>()
    for n: int in [5, 1, 9, 3]:
        heap.push<int>(n)
    end
    print(heap.pop<int>().unwrap_or(0))
    print(strings.pad_left("42", 5, "0"))
    print(math.gcd(48, 36))
    print(iter.range_step(0, 10, 3).sum())
    print(path.normalize("a/./b/../c"))
end
// output:
// 9
// 00042
// 12
// 18
// a/c
```

The modules are `collections`, `strings`, `math`, `option`,
`result`, `iter`, `json`, `reflect`, `path`, `testing`, `random`,
and `time`.
Each has a reference page under the
[standard library](../stdlib/index.md), with signatures, semantics,
and a verified example. Generic methods take explicit type
arguments, as everywhere in Freya.

## JSON

JSON goes through the native primitives over the builtin `JsonValue`
enum. Parsing returns a `Result`; stringifying is compact and
preserves object insertion order.

```freya run
import "std/json" as json

function main() -> void:
    let text: string = "{{\"name\": \"freya\", \"tags\": [1, 2.5, true, null]}"
    match std.json_parse(text):
        Ok(value):
            print(std.json_stringify(value))
            print(json.string_field(value, "name").unwrap_or("?"))
        end
        Err(message):
            print(message)
        end
    end
end
// output:
// {"name":"freya","tags":[1,2.5,true,null]}
// freya
```

Numbers are `float`, nesting is capped at 128 in both directions,
and a non-finite number is an explicit error, never a fabricated
`null`. See [std/json](../stdlib/json.md).

---

Previous: [Errors and testing](errors-and-testing.md) | Next: [Lexical structure](../reference/lexical.md)
