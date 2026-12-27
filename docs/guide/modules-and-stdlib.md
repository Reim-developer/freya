# Modules and the standard library

## Modules

A program is a sequence of modules. The entry module is the file
named on the command line; it imports other modules with `import`.
Every declaration states its visibility explicitly:
`public` exports it to importing modules and `private`
keeps it inside its module.
An import names a crate and a module in its declared tree.
`import std::build from std` binds the full path, so access
is `std::build::Builder` and no short name is created;
`import std::build from std as build` binds the alias, so
access is `build::Builder`; and `uses Builder from
std::build` binds that one declaration directly. Unqualified
names never leak on their own. The alias may be `asynchronous`, a
contextual keyword, so `import std::asynchronous from std as asynchronous`
keeps the module's natural name beside `asynchronous function`
declarations.

This example is three files. First `math.frey`, the root of
the `math` crate:

```freya file group=guide-modules file=math.frey
public constant ANSWER: integer = 42

public function add(a: integer, b: integer) returns integer:
    return a + b
end

private function hidden() returns integer:
    return 0
end
```

The crate is declared in `build.frey`:

```freya file group=guide-modules file=build.frey
import std::build from std as build

public function targets(b: build::Builder) returns build::Graph:
    b.crate("math", root: "math.frey")
    return b.graph([])
end
```

Then `main.frey` imports it by crate name:

```freya run group=guide-modules file=main.frey
import math from math

private use math::add as sum

private function main() returns void:
    print(math::add(1, 2))
    print(sum(3, 4))
    print(math::ANSWER)
end
// output:
// 3
// 7
// 42
```

`private use math::add as sum` binds one imported declaration
under a local name, and `uses add from math` binds it directly
without binding the module. `public use` also re-exports a
declaration, so importers reach it through this module;
re-exporting a private declaration is an error, because
visibility never widens. An import names a crate and a module,
never a file: `import math from math`,
`import core::net::http from core` (access through the full
path), `import core::net::http from core as http` (access
through the alias), and `import std::strings from std as
strings` for the builtin `std` crate. Resolution is explicit
only, through the module tree declared in `build.frey`, a
dependency declared in `deps.frey` and pinned in
`freya.lock` (installed in the FreyaPackages store, or in
place for a consumer path dependency), or the builtin
`std` crate: nothing resolves beside the importing file
or by directory guessing, and `mod.frey` is a module only
as an explicitly declared crate root file or the root of
a dependency package with no `build.frey`. The loader merges a declared module file with its
typed companion. Import cycles are an error
naming the cycle. Each module is loaded and checked once, however
many modules import it. The exact rules are in
[Modules](../reference/modules.md).

## Language builtins in std

The `std` namespace needs no import and holds exactly the
language builtins: `args`, `env`, `exit`,
`spawn`, `block_on`, `channel`, and
`thread_spawn`. Everything else is a module, so a
program's native surface is visible in its imports.

```freya run
import std::random from std as random

private function main() returns void:
    random::seed(42)
    print(random::integer(1, 100))
    print(len(args()))
    match env("FREYA_EXAMPLE_UNSET"):
        case Some(value):
            print(value)
        end
        case None:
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

Modules ship as source in the `std/` directory, imported
from the builtin `std` crate. Algorithms and high-level API are written in
Freya; native hot paths sit behind each module's typed
surface:

```freya run
import std::collections from std as collections
import std::strings from std as strings
import std::math from std as math
import std::iter from std as iter
import std::path from std as path

private function main() returns void:
    mutable variable heap: collections::Heap<integer> = collections::heap_new<integer>()
    for n: integer in [5, 1, 9, 3]:
        heap.push<integer>(n)
    end
    print(heap.pop<integer>().value_or(0))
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
`time`, `fs`, `io`, `asynchronous`, `ffi`, `env`, `process`, `crypto`,
`tcp`, and `testing`.
Each has a reference page under the
[standard library](../stdlib/index.md), with signatures, semantics,
and a verified example. Generic methods take explicit type
arguments, as everywhere in Freya.

## JSON

JSON goes through `std::json` over the builtin `JsonValue`
enumeration. Parsing returns a `Result`; stringifying is compact and
preserves object insertion order.

```freya run
import std::json from std as json

private function main() returns void:
    variable text: string = "{{\"name\": \"freya\", \"tags\": [1, 2.5, true, null]}"
    match json::parse(text):
        case Success(value):
            print(json::stringify(value))
            print(json::string_field(value, "name").value_or("?"))
        end
        case Failure(message):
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
`null`. See [std::json](../stdlib/json.md).

---

Previous: [Errors and testing](errors-and-testing.md) | Next: [Lexical structure](../reference/lexical.md)
