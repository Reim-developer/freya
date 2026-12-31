# Modules

A program is a sequence of modules. The entry module is the file
named on the command line; it imports other modules with `IMPORT`.
A `main` in an imported module is an ordinary function, never an
entry point.

This example is three files. First `containers.frey`, the root
of the `containers` crate:

```freya file group=reference-modules file=containers.frey
FROM std IMPORT typing

PUBLIC GENERIC STRUCTURE Box WHERE T: typing::AnyType:
	PUBLIC MUTABLE VALUE FIELD value: T
END STRUCTURE Box

PUBLIC GENERIC FUNCTION identity(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:
	RETURN value
END FUNCTION identity

PUBLIC GENERIC FUNCTION wrap(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE Box OF T:
	RETURN NEW Box OF T(value: value)
END FUNCTION wrap
```

The crate is declared in `build.frey`, beside the targets:

```freya file group=reference-modules file=build.frey
FROM std IMPORT build

PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:
	b.crate("containers", root: "containers.frey")

	RETURN b.graph(ARRAY END)
END FUNCTION targets
```

Then `main.frey` imports the crate by name:

```freya run group=reference-modules file=main.frey
FROM containers IMPORT containers

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	IMMUTABLE VALUE VARIABLE boxed: containers::Box OF (containers::Box OF integer) =
		containers::wrap OF (containers::Box OF integer)(NEW containers::Box OF integer(value: 42))

	print(containers::identity OF integer(boxed.value.value))
END FUNCTION main
```

**Results**

```text
42
```

## Import rules

- An import names a parent module or crate in its declared
  tree, never a file or a path relative to the importing
  file, and then the names it binds:

  ```freya fragment
  FROM std::build IMPORT Builder
  FROM std::build IMPORT Builder AS BuildBuilder
  FROM std::build IMPORT Builder, Runner AS BuildRunner
  FROM std IMPORT build
  FROM std IMPORT build AS b
  FROM core IMPORT core
  ```

  Each item after `IMPORT` names a declaration of the
  parent module, or a submodule of it. A declaration item
  binds that one declaration directly: access is `Builder`,
  or `BuildBuilder` under its `AS` alias, and the module
  name itself stays unbound. A submodule item binds the
  whole module: access is `build::Builder`, or
  `b::Builder` under its alias, and no longer path is bound
  beside it. A crate root binds whole by naming itself from
  itself, as in `FROM core IMPORT core`, and its
  declarations are reached as `core::answer`. A submodule
  wins over a declaration of the same name in the parent
  module; that declaration stays reachable through the
  whole parent module. There is no star item: every bound
  name is written, however many names one statement binds.
- Resolution is explicit only. The module tree is declared
  in the nearest `build.frey` at or above the importing
  file (see [Crates and the module tree](#crates-and-the-module-tree));
  `std` is the builtin crate and resolves against the
  standard library locations instead; see
  [Standard library overview](../stdlib/index.md#resolution).
  A crate the local tree does not declare resolves only as
  a dependency the importing package's `deps.frey`
  declares and the consumer `freya.lock` pins, from the
  FreyaPackages store or an in-place consumer path
  directory; the store is never scanned by name. Nothing
  resolves beside the importing file or by directory
  guessing: `mod.frey` is a module only when a declaration
  names it as a crate root file, or as the root of a
  dependency package with no `build.frey`. The declared file merges with its typed companion
  `<name>.typed.frey` when both exist (the companion declares
  the native surface of the same module; a name defined in
  both files is an error). An unknown crate, a module no
  declaration names, and a declared file that does not exist
  are errors naming the declaration involved.
- Every declaration states exactly one visibility tier
  explicitly. `PRIVATE` is visible only in its module.
  `PUBLIC` is visible across the project, the defining
  package. `EXPORT` is the stable API outside the package:
  only `EXPORT` declarations are reachable from another
  package, and the standard library surface is `EXPORT`.
  The tiers nest for access: `EXPORT` includes `PUBLIC`
  includes `PRIVATE`, and stacking tiers is an error. A
  class declaration exports the class type at its tier;
  its members keep their own explicit tier (see
  [Classes](classes.md#visibility)). Implement blocks are not
  exported as declarations; methods travel with the receiver
  type, so an `EXPORT STRUCTURE` iterator can be used by
  importing modules outside the package.
- Imported declarations are reached through the bound name:
  the module name (`build::Builder`), its alias
  (`b::Builder`), or the single declaration an import item
  names (`Builder`). The same qualification works in
  every position: `math::add(1, 2)`, `math::Box OF integer`,
  `NEW math::Box OF integer(value: 1)`, `NEW math::Counter("main")`,
  `math::LIMIT`, `IMMUTABLE VALUE VARIABLE f: math::IntegerFunction = math::double`,
  `math::Shape::Circle(2.0)` as a value and as a pattern, a
  trait bound.
  Unqualified imported names do not leak into the importing
  module on their own. Functions, constants, and type
  aliases cross modules the same way.
- A bound name must not collide with a declaration in the
  importing module or with another bound name: an item whose
  name collides is renamed with `AS`, and an alias that
  itself collides is an error. One module must not bind the
  same name twice; the same item written in two files of
  one module binds once.
- Each file is loaded and checked once, however many modules import
  it. Two bound names for the same file denote the same module,
  and its generic instantiations are shared.
- Import cycles are an error. The diagnostic names the cycle, for
  example `import cycle: a.frey -> b.frey -> a.frey` with
  full paths.
- A parse or type error in an imported module is reported
  with that file's path and location. Any error in any module
  prevents execution.

## Crates and the module tree

A crate import names a crate and the modules under it, with
no path relative to the importing file:

```freya fragment
FROM core IMPORT core
FROM core::net IMPORT http
FROM core::net IMPORT http AS web
FROM std IMPORT strings
FROM std::strings IMPORT capitalize
```

The module tree is declared explicitly in `build.frey`, in
the same `targets` function that declares the targets:

```freya check
FROM std IMPORT build

PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:
	b.crate("core", root: "lib/core.frey")
	b.export_module("core::net", files: ARRAY "lib/core/net/tcp.frey", "lib/core/net/http.frey" END)
	b.module("core::helper", files: ARRAY "lib/core/helper.frey" END)

	RETURN b.graph(ARRAY END)
END FUNCTION targets
```

Every node names its files directly. There is no `lib.frey`
convention and no directory guessing: a file no declaration
names is not part of any crate, however it is laid out on
disk, and moving a module file is one `build.frey` edit,
never an import rewrite. Every parent in the tree is
declared explicitly, and a declared file stays inside the
project: root-relative, with no absolute path and no `..`
component. Declarations use string literals, because the
loader reads the tree without executing the build file;
build analysis executes the same calls in the sandbox and
validates the same tree.

A module declaration names its files as a list, and several
files form one module: their declarations merge into one
module, a declaration in one file calls declarations in the
others directly, and a `PRIVATE` declaration is visible
across the files of its module and nowhere else. This is
the partition mechanism for a large module: split it across
named files in one declaration instead of inventing
submodules for file organization. A name defined in two
files of one module is an error naming both files, public
and private alike, and one file belongs to one module:
naming a file in two declarations, or twice in one files
list, is an error. The same import written in two files of
one module binds once. A crate root names one file, and
root files - a crate root, or a `mod.frey` declared as one -
stay thin: declarations and re-exports only, with logic in
the named module files below them.

`b.export_module` declares a module importable from
outside the package. `b.public_module` declares a module
importable from other crates in the same project, not
from outside the package. `b.module` declares a private
module, importable only from modules inside the same
crate; importing it from outside is an error naming the
declaration to change.
Resolution uses the nearest `build.frey` at or above the
importing file, so an installed package carrying its own
`build.frey` resolves its imports against its own tree.
`std` is the one builtin crate and may not be redeclared:
`FROM std IMPORT strings` resolves against the
standard library locations, and `FROM std IMPORT std` is an
error, because `std` is a crate of modules, not a module.
A dependency package needs no crate declaration in the
consumer `build.frey`: `deps.frey` declaring it and
`freya.lock` pinning its version make `FROM greeter IMPORT greeter` reach the package in the FreyaPackages
store (or in place, for a consumer path dependency),
through its own declared tree when it has a `build.frey`
and as the single root module `mod.frey` when it does
not. Before any file in a store entry is read, the entry
is verified against the tree hash `freya.lock` pins for
it; a mismatch is an error naming the package and the
expected and actual hashes, and no package code loads.
An import no `deps.frey` declares is an unknown crate
even when the store holds that package.

An unknown crate is an error listing the declared crates
and the declaration to add. A submodule no declaration
names is an error naming the declaration to add, whether or
not a file exists for it. A declared file that does not
exist is an error naming the declaration and the file
searched; a `mod.frey` beside it is not guessed. When no
`build.frey` exists at or above the importing file, the
error says so and names the declaration to write. An import
from inside a crate naming its own tree is not a cycle; a
cycle across crates is diagnosed as a cycle.

## Re-export

An import binds locally by default: bare and `PRIVATE`
mean the same thing, and nothing an import binds is
visible to modules importing this one. A visibility before
`FROM` re-exports a declaration item at that tier:

```freya fragment
FROM math IMPORT add
PRIVATE FROM math IMPORT add AS plus
PUBLIC FROM math IMPORT add
EXPORT FROM math IMPORT add
```

Functions, structures, classes, enumerations, traits, type
aliases, constants, and annotations can be bound. The
target must be visible at the tier the binding claims (or
itself re-exported, below); binding a private or unknown
declaration is an error, as is a bound name colliding with
a declaration or another bound name.

`PUBLIC FROM math IMPORT add` re-exports the declaration
within the project: modules importing this one reach it as
`mid::add`, bind it with their own `FROM mid IMPORT add`,
or re-export it again with `PUBLIC FROM mid IMPORT add`.
`EXPORT FROM math IMPORT add` re-exports it outside the
package, and re-exports only `EXPORT` declarations: a
`PUBLIC` declaration cannot be promoted across the package
boundary, so a package root (`mod.frey`) re-exports only
`EXPORT` items. Chains resolve to the defining
declaration, so types and generic instantiations are
identical however they were reached. A private import does
not re-export, and re-exporting a private declaration is
an error: no import form widens visibility.

A whole-module item carries no visibility: a module
binding is always local, so `PUBLIC FROM std IMPORT
strings` is an error. Re-export the declarations one by
one, each named.

This example is four files. `lib.frey` defines the declarations:

```freya file group=reference-reexport file=lib.frey
PUBLIC IMMUTABLE VALUE CONSTANT ANSWER: integer = 42

PUBLIC FUNCTION add(IMMUTABLE VALUE a: integer,
	IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer:
	RETURN a + b
END FUNCTION add
```

`build.frey` declares the `lib` and `mid` crates:

```freya file group=reference-reexport file=build.frey
FROM std IMPORT build

PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:
	b.crate("lib", root: "lib.frey")
	b.crate("mid", root: "mid.frey")

	RETURN b.graph(ARRAY END)
END FUNCTION targets
```

`mid.frey` re-exports them:

```freya file group=reference-reexport file=mid.frey
PUBLIC FROM lib IMPORT add, ANSWER
```

`main.frey` reaches them through `mid`:

```freya run group=reference-reexport file=main.frey
FROM mid IMPORT mid
FROM mid IMPORT add AS sum

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	print(mid::add(1, 2))
	print(sum(3, 4))
	print(mid::ANSWER)
END FUNCTION main
```

**Results**

```text
3
7
42
```

---

Previous: [Classes](classes.md) | Next: [Memory and sharing](memory.md)
