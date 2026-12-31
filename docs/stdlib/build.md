# std/build

The declarative project graph a `build.frey` file returns.
Import with `FROM std IMPORT build`. It is the only
module a build file may import; analysis runs in a sandbox
with no file, environment, process, or network capability.
The guide is [Build system](../guide/build-system.md).

The graph declares project structure, not artifacts: the
module tree the loader resolves imports through, and the
test targets `freya test` runs and `freya build` checks.
Programs run on the VM and JIT with `freya run`; no
artifact is produced.

## Target

One declared test target, with `name` and `entry` fields.
Construct targets through `Builder` methods, not literals.

## Graph

The declarative graph: every declared test target plus the
declared module tree, assembled by `Builder.graph`. A
project that declares only a module tree returns an empty
target list: `RETURN b.graph(ARRAY END)`.

## Builder

The builder the host hands to `targets`. A build file
receives a `Builder`; it does not construct one.

| Method | Meaning |
| --- | --- |
| `crate(name, root:)` | Declare a crate root file. |
| `public_module(path, files:)` | Declare a public module in the tree; the files list names every file of the module. |
| `export_module(path, files:)` | Declare an exported module in the tree, the module other packages may import; the files list names every file of the module. |
| `module(path, files:)` | Declare a private module in the tree; the files list names every file of the module. |
| `freya_test(name, entry:)` | A test target: `freya test` in the project runs the entry module's test blocks; `freya build` checks the entry, including its test blocks, and produces no artifact. |
| `graph(targets)` | Assemble the graph from declared targets. |

Declared paths are relative to the project root and may
not escape it or contain glob characters. Duplicate target
names and duplicate module declarations are analysis
errors.

---

Previous: [std/testing](testing.md) |
Next: [std/deps](deps.md)
