# Modules

A program is a sequence of modules. The entry module is the file
named on the command line; it imports other modules with `import`.
A `main` in an imported module is an ordinary function, never an
entry point.

This example is two files. First `containers.frey`:

```freya file group=reference-modules file=containers.frey
pub struct Box<T>:
    value: T
end

pub function identity<T>(value: T) -> T:
    return value
end

pub function wrap<T>(value: T) -> Box<T>:
    return Box<T> { value: value }
end
```

Then `main.frey`, in the same directory:

```freya run group=reference-modules file=main.frey
import "containers" as containers

function main() -> void:
    let boxed: containers::Box<containers::Box<int>> =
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
  `<name>/lib.frey` with its own optional companion. A file
  module and a directory module of the same name in the same
  place are ambiguous and an error naming both. When nothing
  exists beside the importer, `vendor/` beside the importer and
  each ancestor directory is searched the same way, so a
  vendored package imports by name; a file beside the importer
  shadows a vendored package of the same name. `std/<name>`
  paths resolve against the standard library locations instead;
  see [Standard library overview](../stdlib/index.md#resolution).
  A missing module is an error naming the forms searched.
- Declarations are private to their module by default.
  `pub function`, `pub struct`, `pub class`, `pub enum`, `pub type`,
  and `pub const` export a declaration, as do `pub generator
  function` and `pub trait`. A `pub class` exports the class type;
  its members keep their own visibility, private by default (see
  [Classes](classes.md#visibility)). Impl blocks are not exported
  as declarations; methods travel with the receiver type, so a
  `pub struct` iterator can be used by importing modules.
- Imported declarations are reached through the module alias:
  `math::add(1, 2)`, `math::Box<int>`, `math::Box<int> { value: 1 }`,
  `math::Counter::new("main")`, `math::LIMIT`,
  `let f: math::IntFn = math::double`. Unqualified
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

## Crates and the declared graph

A crate import names a crate and the modules under it, with
no path relative to the importing file:

```text
import core as core
import core::net::http as http
import std::strings as strings
```

The crates of a project are declared explicitly in
`deps.frey`, beside `build.frey` at the project root. The
file is data, not a program: one `pub const` per crate
naming its root module file, relative to `deps.frey`
itself. Nothing else may be declared in it.

```text
pub const core: string = "lib/core.frey"
pub const greeter: string = "vendor/greeter/lib.frey"
```

`build.frey` declares targets and their dependencies;
`deps.frey` declares which crate names those targets may
import and where each crate root lives. Resolution uses the
nearest `deps.frey` at or above the importing file, so a
vendored crate carrying its own `deps.frey` resolves its
imports against its own graph, and moving a module inside a
crate never rewrites its imports. A crate root must stay
inside the project: no absolute path and no `..` component.
A crate name denotes one root; declaring it twice is an
error naming both roots. `std` is the one builtin crate and
may not be redeclared: `import std::strings as strings`
resolves against the standard library locations, and
`import std as std` is an error, because `std` is a crate
of modules, not a module.

Submodules live beside the crate root file. With root
`lib/core.frey`, `core::net::http` probes `lib/net/http` as
a file module merged with its typed companion, or as the
directory module `lib/net/http/lib.frey`; both forms
existing is ambiguous and an error naming both, exactly as
for a relative import. An unknown crate is an error listing
the declared crates and the declaration to add; an unknown
submodule names the crate root and the forms searched. When
no `deps.frey` exists at or above the importing file, the
error says so and names the declaration to write.

## Migrating relative imports

The string form keeps its meaning: `import "containers" as
containers` resolves beside the importing file, then in
`vendor/`, and `import "std/strings" as strings` resolves
against the standard library. A project migrates by adding
`deps.frey` and rewriting each import whose first component
names a declared crate to the crate spelling:
`import "core/net/http" as http` becomes
`import core::net::http as http`, and a vendored
`import "greeter" as greeter` becomes
`import greeter as greeter` once `greeter` is declared with
its vendored root. Until an import is rewritten, the loader
diagnoses it: when the string form also resolves relative
to the importing file or in `vendor/`, the import is
ambiguous and the error names the declared crate, the
relative module, and the crate spelling; when nothing
resolves relative to the importer, the error names the
declared crate and the crate spelling to write. String
imports whose first component is not a declared crate are
unchanged, so a project migrates one crate at a time.

## Use and re-export

`use math::add` binds one imported declaration under its own name in
this module; `use math::add as plus` binds it under a new name.
Functions, structs, classes, enums, type aliases, constants, and
macros can be bound. A `pub` macro declaration of any form
(`macro_rules!`, `template`, or `macro`) is invoked
through its alias as `alias::name!(...)` or bound with `use` and
invoked unqualified; a private macro is an error from another
module. Free identifiers in a transcriber resolve in the
invoking module. See [Macros](../guide/macros.md). The target must be `pub` in its module (or itself
re-exported, below); binding a private or unknown declaration is an
error, as is a bound name colliding with a declaration, a module
alias, or another use binding.

`pub use math::add` also re-exports the declaration: modules
importing this one reach it as `mid::add`, bind it with their own
`use mid::add`, or re-export it again with `pub use mid::add`. Chains
resolve to the defining declaration, so types and generic
instantiations are identical however they were reached. A plain
`use` does not re-export. Re-exporting a private declaration is an
error: `pub use` cannot widen visibility.

This example is three files. `lib.frey` defines the declarations:

```freya file group=reference-reexport file=lib.frey
pub const ANSWER: int = 42

pub function add(a: int, b: int) -> int:
    return a + b
end
```

`mid.frey` re-exports them:

```freya file group=reference-reexport file=mid.frey
import "lib" as lib

pub use lib::add
pub use lib::ANSWER
```

`main.frey` reaches them through `mid`:

```freya run group=reference-reexport file=main.frey
import "mid" as mid

use mid::add as sum

function main() -> void:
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
