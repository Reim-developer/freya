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
import "containers.frey" as containers

function main() -> void:
    let boxed: containers.Box<containers.Box<int>> =
        containers.wrap<containers.Box<int>>(
            containers.Box<int> { value: 42 })
    print(containers.identity<int>(boxed.value.value))
end
// output:
// 42
```

## Import rules

- The import path is relative to the directory of the importing
  file and must end in `.frey`. Absolute paths are rejected. There
  are no search paths and no package manager. The one exception is
  `std/<name>.frey` standard library paths; see
  [Standard library overview](../stdlib/index.md#resolution).
- Declarations are private to their module by default.
  `pub function`, `pub struct`, `pub class`, `pub enum`, `pub type`,
  and `pub const` export a declaration, as do `pub generator
  function` and `pub trait`. A `pub class` exports the class type;
  its members keep their own visibility, private by default (see
  [Classes](classes.md#visibility)). Impl blocks are not exported
  as declarations; methods travel with the receiver type, so a
  `pub struct` iterator can be used by importing modules.
- Imported declarations are reached through the module alias:
  `math.add(1, 2)`, `math.Box<int>`, `math.Box<int> { value: 1 }`,
  `math.Counter::new("main")`, `math.LIMIT`,
  `let f: math.IntFn = math.double`. Unqualified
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

## Use and re-export

`use math.add` binds one imported declaration under its own name in
this module; `use math.add as plus` binds it under a new name.
Functions, structs, classes, enums, type aliases, constants, and
macros can be bound. A `pub` macro declaration of any form
(`macro_rules!`, `template`, or `macro`) is invoked
through its alias as `alias.name!(...)` or bound with `use` and
invoked unqualified; a private macro is an error from another
module. Free identifiers in a transcriber resolve in the
invoking module. See [Macros](../guide/macros.md). The target must be `pub` in its module (or itself
re-exported, below); binding a private or unknown declaration is an
error, as is a bound name colliding with a declaration, a module
alias, or another use binding.

`pub use math.add` also re-exports the declaration: modules
importing this one reach it as `mid.add`, bind it with their own
`use mid.add`, or re-export it again with `pub use mid.add`. Chains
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
import "lib.frey" as lib

pub use lib.add
pub use lib.ANSWER
```

`main.frey` reaches them through `mid`:

```freya run group=reference-reexport file=main.frey
import "mid.frey" as mid

use mid.add as sum

function main() -> void:
    print(mid.add(1, 2))
    print(sum(3, 4))
    print(mid.ANSWER)
end
// output:
// 3
// 7
// 42
```

---

Previous: [Classes](classes.md) | Next: [Memory and sharing](memory.md)
