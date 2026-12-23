# Modules

A program is a sequence of modules. The entry module is the file
named on the command line; it imports other modules with `import`.
A `main` in an imported module is an ordinary function, never an
entry point.

This example is two files. First `containers.frey`:

```freya file group=reference-modules file=containers.frey
public struct Box<T>:
    public value: T
end

public function identity<T>(value: T) -> T:
    return value
end

public function wrap<T>(value: T) -> Box<T>:
    return Box<T> { value: value }
end
```

Then `main.frey`, in the same directory:

```freya run group=reference-modules file=main.frey
import "containers" as containers

private function main() -> void:
    var boxed: containers::Box<containers::Box<int>> =
        containers::wrap<containers::Box<int>>(
            containers::Box<int> { value: 42 })
    print(containers::identity<int>(boxed.value.value))
end
// output:
// 42
```

## Import rules

- An import names a module, not a file: `import "containers" as
  containers`, `import "std/strings" as strings`,
  `import "greeter" as greeter`. The `.frey` extension may be
  written or omitted; `import "containers.frey"` and
  `import "containers"` resolve to the same module. Absolute
  paths are rejected, and a final component carrying some other
  extension does not name a module.
- Resolution is deterministic. A relative name resolves beside
  the importing file: `<name>.frey` merged with its typed
  companion `<name>.typed.frey` when both exist (the companion
  declares the native surface of the same module; a name defined
  in both files is an error), or the directory module
  `<name>/mod.frey` with its own optional companion. A file
  module and a directory module of the same name in the same
  place are ambiguous and an error naming both. When nothing
  exists beside the importer, `vendor/` beside the importer and
  each ancestor directory is searched the same way, so a
  vendored package imports by name; a file beside the importer
  shadows a vendored package of the same name. `std/<name>`
  paths resolve against the standard library locations instead;
  see [Standard library overview](../stdlib/index.md#resolution).
  A missing module is an error naming the forms searched.
- Every declaration states its visibility explicitly.
  `public function`, `public struct`, `public class`,
  `public enum`, `public type`, and `public const` export a
  declaration, as do `public generator function` and
  `public trait`; the `private` forms are visible only in
  their module. A `public class` exports the class type; its
  members keep their own explicit visibility (see
  [Classes](classes.md#visibility)). Impl blocks are not
  exported as declarations; methods travel with the receiver
  type, so a `public struct` iterator can be used by importing
  modules.
- Imported declarations are reached through the module alias:
  `math::add(1, 2)`, `math::Box<int>`, `math::Box<int> { value: 1 }`,
  `new math::Counter("main")`, `math::LIMIT`,
  `var f: math::IntFn = math::double`. Unqualified
  imported names do not leak into the importing module on their own.
  Functions, constants, and type aliases cross modules the same way.
- An import alias must not collide with a declaration in the
  importing module, and one module must not import the same alias
  twice.
- Each file is loaded and checked once, however many modules import
  it. Two aliases for the same file denote the same module, and its
  generic instantiations are shared.
- Import cycles are an error. The diagnostic names the cycle, for
  example `import cycle: a.frey -> b.frey -> a.frey` with full
  paths.
- A missing imported file, and a parse or type error in an imported
  module, are reported with that file's path and location. Any
  error in any module prevents execution.

## Crates and the module tree

A crate import names a crate and the modules under it, with
no path relative to the importing file:

```text
import core as core
import core::net::http as http
import std::strings as strings
```

The module tree is declared explicitly in `build.frey`, in
the same `targets` function that declares the targets:

```text
b.crate("core", root: "lib/core.frey")
b.public_module("core::net", file: "lib/core/net.frey")
b.public_module("core::net::http", file: "lib/core/net/http.frey")
b.module("core::helper", file: "lib/core/helper.frey")
b.crate("greeter", root: "vendor/greeter/src/greeter.frey")
```

Every node names its file directly. There is no `lib.frey`
convention and no directory guessing: a file no declaration
names is not part of any crate, however it is laid out on
disk, and moving a module file is one `build.frey` edit,
never an import rewrite. Every parent in the tree is
declared explicitly, a tree path denotes one file, and a
declared file stays inside the project: root-relative, with
no absolute path and no `..` component. Declarations use
string literals, because the loader reads the tree without
executing the build file; build analysis executes the same
calls in the sandbox and validates the same tree.

`b.public_module` declares a module importable from outside
its crate. `b.module` declares a private module, importable
only from modules inside the same crate; importing it from
outside is an error naming the declaration to change.
Resolution uses the nearest `build.frey` at or above the
importing file, so a vendored crate carrying its own
`build.frey` resolves its imports against its own tree.
`std` is the one builtin crate and may not be redeclared:
`import std::strings as strings` resolves against the
standard library locations, and `import std as std` is an
error, because `std` is a crate of modules, not a module.

An unknown crate is an error listing the declared crates
and the declaration to add. A submodule no declaration
names is an error naming the declaration to add, whether or
not a file exists for it. A declared file that does not
exist, or that exists as both a file module and a directory
module (`<name>.frey` and `<name>/mod.frey`), is an error
naming the declaration and the forms searched. When no
`build.frey` exists at or above the importing file, the
error says so and names the declaration to write. An import
from inside a crate naming its own tree is not a cycle; a
cycle across crates is diagnosed as a cycle.

## Migrating relative imports

The string form keeps its meaning: `import "containers" as
containers` resolves beside the importing file, then in
`vendor/`, and `import "std/strings" as strings` resolves
against the standard library. A project migrates by
declaring the tree in `build.frey` and rewriting each
import whose first component names a declared crate to the
crate spelling: `import "core/net/http" as http` becomes
`import core::net::http as http`, and a vendored
`import "greeter" as greeter` becomes
`import greeter as greeter` once `greeter` is declared with
its vendored root. Until an import is rewritten, the loader
diagnoses it: when the string form also resolves relative
to the importing file or in `vendor/`, the import is
ambiguous and the error names the declared crate, the
relative module, and the crate spelling; when nothing
resolves relative to the importer, the error names the
declared crate and the crate spelling to write. The same
diagnostic applies to any string spelling that resolves to
a declared tree node, including a relative path:
`import "../lib/core" as core` in a project declaring
`b.crate("core", root: "lib/core.frey")` is an error naming
`import core as core`, and a relative path to a private
module from outside its crate also names the
`b.public_module` declaration that would export it. String
imports resolving to no declared node are unchanged, so a
project migrates one crate at a time.

## Use and re-export

`private use math::add` binds one imported declaration under its
own name in this module; `private use math::add as plus` binds it
under a new name. Functions, structs, classes, enums, type
aliases, constants, and macros can be bound. A `public` macro
declaration of any form
(`macro_rules!`, `template`, or `macro`) is invoked
through its alias as `alias::name!(...)` or bound with `private use` and
invoked unqualified; a private macro is an error from another
module. Free identifiers in a transcriber resolve in the
invoking module. See [Macros](../guide/macros.md). The target must
be `public` in its module (or itself re-exported, below); binding
a private or unknown declaration is an
error, as is a bound name colliding with a declaration, a module
alias, or another use binding.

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

This example is three files. `lib.frey` defines the declarations:

```freya file group=reference-reexport file=lib.frey
public const ANSWER: int = 42

public function add(a: int, b: int) -> int:
    return a + b
end
```

`mid.frey` re-exports them:

```freya file group=reference-reexport file=mid.frey
import "lib" as lib

public use lib::add
public use lib::ANSWER
```

`main.frey` reaches them through `mid`:

```freya run group=reference-reexport file=main.frey
import "mid" as mid

private use mid::add as sum

private function main() -> void:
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
