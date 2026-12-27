# Modules

A program is a sequence of modules. The entry module is the file
named on the command line; it imports other modules with `import`.
A `main` in an imported module is an ordinary function, never an
entry point.

This example is three files. First `containers.frey`, the root
of the `containers` crate:

```freya file group=reference-modules file=containers.frey
import std::typing from std as typing

public generic structure Box where T: typing::AnyType:
    public field value: T
end

public generic function identity(value: T) where T: typing::AnyType returns T:
    return value
end

public generic function wrap(value: T) where T: typing::AnyType returns Box<T>:
    return new Box<T>(value: value)
end
```

The crate is declared in `build.frey`, beside the targets:

```freya file group=reference-modules file=build.frey
import std::build from std as build

public function targets(b: build::Builder) returns build::Graph:
    b.crate("containers", root: "containers.frey")
    return b.graph([])
end
```

Then `main.frey` imports the crate by name:

```freya run group=reference-modules file=main.frey
import containers from containers

private function main() returns void:
    variable boxed: containers::Box<containers::Box<integer>> =
        containers::wrap<containers::Box<integer>>(
            new containers::Box<integer>(value: 42))
    print(containers::identity<integer>(boxed.value.value))
end
// output:
// 42
```

## Import rules

- An import names a crate and a module in its declared tree,
  never a file or a path relative to the importing file.
  There are three forms:

  ```text
  import std::build from std
  import std::build from std as build
  uses Builder from std::build
  ```

  The first binds the full path and no short name: access is
  `std::build::Builder`, `std::build::Target`. The
  second binds the alias: access is `build::Builder`. The
  third binds that one declaration directly: access is
  `Builder`. The module path may omit the crate prefix it
  repeats after `from`, so `import build from std` and
  `import net::http from core` name the same modules as
  `import std::build from std` and
  `import core::net::http from core`. A crate root imports
  as `import core from core`, and its declarations are
  reached as `core::answer`.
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
- Every declaration states its visibility explicitly.
  `public function`, `public structure`, `public class`,
  `public enumeration`, `public type`, and `public constant` export a
  declaration, as do `public generator function` and
  `public trait`; the `private` forms are visible only in
  their module. A `public class` exports the class type; its
  members keep their own explicit visibility (see
  [Classes](classes.md#visibility)). Implement blocks are not
  exported as declarations; methods travel with the receiver
  type, so a `public structure` iterator can be used by importing
  modules.
- Imported declarations are reached through the bound name:
  the full path (`std::build::Builder`), the alias
  (`build::Builder`), or the single declaration a `uses`
  binding names (`Builder`). The same qualification works in
  every position: `math::add(1, 2)`, `math::Box<integer>`,
  `new math::Box<integer>(value: 1)`, `new math::Counter("main")`,
  `math::LIMIT`, `variable f: math::IntegerFunction = math::double`,
  `math::Shape::Circle(2.0)` as a value and as a pattern, a
  trait bound, and a macro invocation `math::name!(...)`.
  Unqualified imported names do not leak into the importing
  module on their own. Functions, constants, and type
  aliases cross modules the same way.
- A bound module name (the full path, or an `as` alias) must not
  collide with a declaration in the importing module, and one
  module must not bind the same name twice.
- Each file is loaded and checked once, however many modules import
  it. Two bound names for the same file denote the same module,
  and its generic instantiations are shared.
- Import cycles are an error. The diagnostic names the cycle, for
  example `import cycle: a.frey -> b.frey -> a.frey` with full
  paths.
- A parse or type error in an imported module is reported
  with that file's path and location. Any error in any module
  prevents execution.

## Crates and the module tree

A crate import names a crate and the modules under it, with
no path relative to the importing file:

```text
import core from core
import core::net::http from core
import core::net::http from core as http
import std::strings from std as strings
uses capitalize from std::strings
```

The module tree is declared explicitly in `build.frey`, in
the same `targets` function that declares the targets:

```text
b.crate("core", root: "lib/core.frey")
b.public_module("core::net",
    files: ["lib/core/net/tcp.frey",
            "lib/core/net/http.frey"])
b.module("core::helper", files: ["lib/core/helper.frey"])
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
others directly, and a `private` declaration is visible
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

`b.public_module` declares a module importable from outside
its crate. `b.module` declares a private module, importable
only from modules inside the same crate; importing it from
outside is an error naming the declaration to change.
Resolution uses the nearest `build.frey` at or above the
importing file, so an installed package carrying its own
`build.frey` resolves its imports against its own tree.
`std` is the one builtin crate and may not be redeclared:
`import std::strings from std` resolves against the
standard library locations, and `import std from std` is an
error, because `std` is a crate of modules, not a module.
A dependency package needs no crate declaration in the
consumer `build.frey`: `deps.frey` declaring it and
`freya.lock` pinning its version make `import greeter
from greeter` reach the package in the FreyaPackages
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

## Use and re-export

`uses add from math` binds one declaration of a crate module
directly under its own name, without binding the module.
`private use math::add` does the same through a module name
already bound in this module (an `as` alias or a full path),
and `private use math::add as plus` binds it under a new name.
Functions, structures, classes, enumerations, type aliases, constants,
and macros can be bound. A `public` macro
declaration of any form
(`macro_rules!`, `template`, or `macro`) is invoked
through its bound module name as `alias::name!(...)` or
`crate::module::name!(...)`, or bound with `uses` or
`private use` and invoked unqualified; a private macro is an
error from another module. Free identifiers in a transcriber resolve in the
invoking module. See [Macros](../guide/macros.md). The target must
be `public` in its module (or itself re-exported, below); binding
a private or unknown declaration is an
error, as is a bound name colliding with a declaration, a bound
module name, or another use binding.

`public use math::add` also re-exports the declaration: modules
importing this one reach it as `mid::add`, bind it with their own
`private use mid::add`, or re-export it again with
`public use mid::add`. Chains resolve to the defining
declaration, so types and generic instantiations are identical
however they were reached. A `private use` does not re-export.
Re-exporting a private declaration is an error: `public use`
cannot widen visibility.

`private use math::*` is a spread import: it binds every public
declaration of `math` - including names `math` itself
re-exports with `public use` - under its own name, exactly as
if each had been written as its own `private use`. `public use math::*`
re-exports them all the same way. Private declarations are
never bound. A spread import cannot be renamed with `as`,
and a name it binds colliding with a declaration, a module
alias, or another use binding is the same error as for a
written `use`.

This example is four files. `lib.frey` defines the declarations:

```freya file group=reference-reexport file=lib.frey
public constant ANSWER: integer = 42

public function add(a: integer, b: integer) returns integer:
    return a + b
end
```

`build.frey` declares the `lib` and `mid` crates:

```freya file group=reference-reexport file=build.frey
import std::build from std as build

public function targets(b: build::Builder) returns build::Graph:
    b.crate("lib", root: "lib.frey")
    b.crate("mid", root: "mid.frey")
    return b.graph([])
end
```

`mid.frey` re-exports them:

```freya file group=reference-reexport file=mid.frey
import lib from lib

public use lib::add
public use lib::ANSWER
```

`main.frey` reaches them through `mid`:

```freya run group=reference-reexport file=main.frey
import mid from mid

private use mid::add as sum

private function main() returns void:
    print(mid::add(1, 2))
    print(sum(3, 4))
    print(mid::ANSWER)
end
// output:
// 3
// 7
// 42
```

---

Previous: [Classes](classes.md) | Next: [Memory and sharing](memory.md)
