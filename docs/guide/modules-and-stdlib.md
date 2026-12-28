# Modules and the standard library

## Modules

A program is a sequence of modules. The entry module is the file
named on the command line; it imports other modules with `IMPORT`.
Every declaration states its visibility explicitly:
`PUBLIC` exports it to importing modules and `PRIVATE`
keeps it inside its module.
An import names a crate and a module in its declared tree.
`IMPORT std::build FROM std` binds the full path, so access
is `std::build::Builder` and no short name is created;
`IMPORT std::build FROM std AS build` binds the alias, so
access is `build::Builder`; and `USES Builder FROM
std::build` binds that one declaration directly. Unqualified
names never leak on their own. The alias may be `asynchronous`, a
contextual keyword, so `IMPORT std::asynchronous FROM std AS asynchronous`
keeps the module's natural name beside `ASYNCHRONOUS FUNCTION`
declarations.

This example is three files. First `math.frey`, the root of
the `math` crate:

```freya file group=guide-modules file=math.frey
PUBLIC CONSTANT ANSWER: integer = 42

PUBLIC FUNCTION add(a: integer, b: integer) RETURNS integer:
    RETURN a + b
END FUNCTION add

PRIVATE FUNCTION hidden() RETURNS integer:
    RETURN 0
END FUNCTION hidden
```

The crate is declared in `build.frey`:

```freya file group=guide-modules file=build.frey
IMPORT std::build FROM std AS build

PUBLIC FUNCTION targets(b: build::Builder) RETURNS build::Graph:
    b.crate("math", root: "math.frey")
    RETURN b.graph(ARRAY END)
END FUNCTION targets
```

Then `main.frey` imports it by crate name:

```freya run group=guide-modules file=main.frey
IMPORT math FROM math

PRIVATE USE math::add AS sum

PRIVATE FUNCTION main() RETURNS void:
    print(math::add(1, 2))
    print(sum(3, 4))
    print(math::ANSWER)
END FUNCTION main
```

**Results**

```text
3
7
42
```

`PRIVATE USE math::add AS sum` binds one imported declaration
under a local name, and `USES add FROM math` binds it directly
without binding the module. `PUBLIC USE` also re-exports a
declaration, so importers reach it through this module;
re-exporting a private declaration is an error, because
visibility never widens. An import names a crate and a module,
never a file: `IMPORT math FROM math`,
`IMPORT core::net::http FROM core` (access through the full
path), `IMPORT core::net::http FROM core AS http` (access
through the alias), and `IMPORT std::strings FROM std AS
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
IMPORT std::random FROM std AS random

PRIVATE FUNCTION main() RETURNS void:
    random::seed(42)
    print(random::integer(1, 100))
    print(len(args()))
    MATCH env("FREYA_EXAMPLE_UNSET"):
        CASE Some(value):
            print(value)
        END
        CASE None:
            print("unset")
        END
    END
END FUNCTION main
```

**Results**

```text
1
0
unset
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
IMPORT std::collections FROM std AS collections
IMPORT std::strings FROM std AS strings
IMPORT std::math FROM std AS math
IMPORT std::iter FROM std AS iter
IMPORT std::path FROM std AS path

PRIVATE FUNCTION main() RETURNS void:
    MUTABLE VARIABLE heap: collections::Heap OF integer = collections::heap_new OF integer()
    FOR n: integer IN ARRAY 5, 1, 9, 3 END:
        heap.push OF integer(n)
    END
    print(heap.pop OF integer().value_or(0))
    print(strings::pad_left("42", 5, "0"))
    print(math::gcd(48, 36))
    print(iter::range_step(0, 10, 3).sum())
    print(path::normalize("a/./b/../c"))
END FUNCTION main
```

**Results**

```text
9
00042
12
18
a/c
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
IMPORT std::json FROM std AS json

PRIVATE FUNCTION main() RETURNS void:
    VARIABLE text: string = "{{\"name\": \"freya\", \"tags\": [1, 2.5, true, null]}"
    MATCH json::parse(text):
        CASE Success(value):
            print(json::stringify(value))
            print(json::string_field(value, "name").value_or("?"))
        END
        CASE Failure(message):
            print(message)
        END
    END
END FUNCTION main
```

**Results**

```text
{"name":"freya","tags":[1,2.5,true,null]}
freya
```

Numbers are `float`, nesting is capped at 128 in both directions,
and a non-finite number is an explicit error, never a fabricated
`null`. See [std::json](../stdlib/json.md).

---

Previous: [Errors and testing](errors-and-testing.md) | Next: [Lexical structure](../reference/lexical.md)
