# Modules and the standard library

## Modules

A program is a sequence of modules. The entry module is the
file named on the command line.
Every declaration states its visibility explicitly:
`PUBLIC` exports it to importing modules and `PRIVATE`
keeps it inside its module.
An import names a parent module or crate in its declared
tree, then the names it binds. `FROM std IMPORT build`
binds the whole module, so access is `build::Builder`;
`FROM std IMPORT build AS b` binds it under an alias, so
access is `b::Builder`; and `FROM std::build IMPORT
Builder` binds that one declaration directly, without
binding the module. Several names bind in one statement,
each with its own optional `AS` alias, and there is no
star item. Unqualified names never leak on their own. An
item may be `asynchronous`, a contextual keyword, so
`FROM std IMPORT asynchronous` keeps the module's natural
name beside `ASYNCHRONOUS FUNCTION` declarations.

This example is three files. First `math.frey`, the root of
the `math` crate:

```freya file group=guide-modules file=math.frey
PUBLIC IMMUTABLE VALUE CONSTANT ANSWER: integer = 42

PUBLIC FUNCTION add(IMMUTABLE VALUE a: integer,
	IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer:
	RETURN a + b
END FUNCTION add

PRIVATE FUNCTION hidden() RETURNS IMMUTABLE VALUE integer:
	RETURN 0
END FUNCTION hidden
```

The crate is declared in `build.frey`:

```freya file group=guide-modules file=build.frey
FROM std IMPORT build

PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:
	b.crate("math", root: "math.frey")

	RETURN b.graph(ARRAY END)
END FUNCTION targets
```

Then `main.frey` imports it by crate name:

```freya run group=guide-modules file=main.frey
FROM math IMPORT math

FROM math IMPORT add AS sum

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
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

A visibility before `FROM` re-exports a declaration item, so
`PUBLIC FROM math IMPORT add` lets importers reach it through
this module. Resolution is explicit only, through the declared
module tree, a declared dependency, or the builtin `std`
crate. The exact rules are in
[Modules](../reference/modules.md).

## Language builtins in std

The `std` namespace needs no import and holds exactly the
language builtins; everything else is a module, so a
program's native surface is visible in its imports. The
closed list is in
[Language builtins in std](../stdlib/builtins.md).

```freya run
FROM std IMPORT random

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	random::seed(42)
	print(random::integer(1, 100))
	print(len(args()))

	MATCH env("FREYA_EXAMPLE_UNSET"):
		CASE Some(IMMUTABLE VALUE value):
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

## Standard library modules

Modules are imported from the builtin `std` crate:

```freya run
FROM std IMPORT collections
FROM std IMPORT strings
FROM std IMPORT math
FROM std IMPORT iter
FROM std IMPORT path

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	MUTABLE VALUE VARIABLE heap: collections::Heap OF integer = collections::heap_new OF integer()

	FOR IMMUTABLE VALUE n: integer IN ARRAY 5, 1, 9, 3 END:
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

Module signatures and semantics are in the
[standard library reference](../stdlib/index.md).

## JSON

JSON goes through `std::json` over the builtin `JsonValue`
enumeration. Parsing returns a `Result`; stringifying is compact and
preserves object insertion order.

```freya run
FROM std IMPORT json

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	IMMUTABLE VALUE VARIABLE text: string = "{{\"name\": \"freya\", \"tags\": [1, 2.5, true, null]}"

	MATCH json::parse(text):
		CASE Success(IMMUTABLE VALUE value):
			print(json::stringify(value))
			print(json::string_field(value, "name").value_or("?"))
		END

		CASE Failure(IMMUTABLE VALUE message):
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

See [std/json](../stdlib/json.md) for the semantics.

---

Previous: [Errors and testing](errors-and-testing.md) | Next: [Lexical structure](../reference/lexical.md)
