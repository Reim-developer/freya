# Modules and the standard library

## Modules

A program is a sequence of modules. The entry module is the file
named on the command line; it imports other modules with `import`.
Every declaration states its visibility explicitly:
`public` exports it to importing modules and `private`
keeps it inside its module.
Imported declarations are reached through the module alias, so
unqualified names never leak. The alias may be `async`, a
contextual keyword, so `import "std/async" as async` keeps the
module's natural name beside `async function` declarations.

This example is two files. First `math.frey`:

```freya file group=guide-modules file=math.frey
public const ANSWER: int = 42

public function add(a: int, b: int) -> int:
    return a + b
end

private function hidden() -> int:
    return 0
end
```

Then `main.frey`, in the same directory:

```freya run group=guide-modules file=main.frey
import "math" as math

private use math::add as sum

private function main() -> void:
    print(math::add(1, 2))
    print(sum(3, 4))
    print(math::ANSWER)
end
// output:
// 3
// 7
// 42
```

`private use math::add as sum` binds one imported declaration under a local
name. `public use` also re-exports it, so importers reach it through
this module; re-exporting a private declaration is an error, because
visibility never widens. An import names a module, not a file:
`import "math" as math` and `import "std/strings" as strings`,
with no extension to write and no typed companion to know about;
the loader merges a module's Freya implementation with the typed
declaration of its native surface. In a project, imports name
crates instead of paths: `import core::net::http as http`
resolves through the module tree declared in `build.frey`,
never relative to the importing file, and
`import std::strings as strings` names the builtin `std`
crate. Import cycles are an error
naming the cycle. Each module is loaded and checked once, however
many modules import it. The exact rules are in
[Modules](../reference/modules.md).

## Language builtins in std

The `std` namespace needs no import and holds exactly the
language builtins: `args`, `env`, `exit`,
`spawn`, `block_on`, `channel`, and
`thread_spawn`. Everything else is a module, so a
program's host surface is visible in its imports.

```freya run
import "std/random" as random

private function main() -> void:
    random::seed(42)
    print(random::int(1, 100))
    print(len(args()))
    match env("FREYA_EXAMPLE_UNSET"):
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

Arguments after the script path are available as `args()`.
Random is seeded and reproducible: an unseeded program draws the
same sequence on every run. It is not cryptographic. The closed
builtin list is specified in
[Language builtins in std](../stdlib/builtins.md).

## Standard library modules

Modules ship as source in the `std/` directory, imported with
a `std/` path. Algorithms and high-level API are written in
Freya; native hot paths sit behind each module's typed
surface:

```freya run
import "std/collections" as collections
import "std/strings" as strings
import "std/math" as math
import "std/iter" as iter
import "std/path" as path

private function main() -> void:
    mutable var heap: collections::Heap<int> = collections::heap_new<int>()
    for n: int in [5, 1, 9, 3]:
        heap.push<int>(n)
    end
    print(heap.pop<int>().unwrap_or(0))
    print(strings::pad_left("42", 5, "0"))
    print(math::gcd(48, 36))
    print(iter::range_step(0, 10, 3).sum())
    print(path::normalize("a/./b/../c"))
end
// output:
// 9
// 00042
// 12
// 18
// a/c
```

The modules are `collections`, `strings`, `math`, `option`,
`result`, `iter`, `json`, `https`, `reflect`, `path`, `random`,
`time`, `fs`, `io`, `async`, `ffi`, `env`, `process`, `crypto`,
`tcp`, and `testing`.
Each has a reference page under the
[standard library](../stdlib/index.md), with signatures, semantics,
and a verified example. Generic methods take explicit type
arguments, as everywhere in Freya.

## JSON

JSON goes through `std/json` over the builtin `JsonValue`
enum. Parsing returns a `Result`; stringifying is compact and
preserves object insertion order.

```freya run
import "std/json" as json

private function main() -> void:
    var text: string = "{{\"name\": \"freya\", \"tags\": [1, 2.5, true, null]}"
    match json::parse(text):
        Ok(value):
            print(json::stringify(value))
            print(json::string_field(value, "name").unwrap_or("?"))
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
