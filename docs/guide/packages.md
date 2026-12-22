# Packages

A package is a directory with a `freya.toml` manifest and
a `build.frey` declaring its targets; both are standard
requirements, and `freya pkg add`/`install` refuse a
directory missing `build.frey`:

```toml
[package]
name = "app"
version = "0.1.0"

[dependencies]
greeter = { path = "../greeter" }
helper = { git = "https://example.com/helper.git", tag = "v1.0.0" }
json = "^1.2.0"
```

`freya new <name>` creates the standard project in
`./<name>/`; `freya pkg init [name]` creates it in the
current directory: the manifest, a `build.frey` declaring one `freya_binary`
target named after the package, and `src/main.frey`.
`freya pkg add <name> [--path <dir> | --git <url> | <constraint>]`
records a dependency and installs it.
`freya pkg install` (also `vendor` and `update`) resolves
every dependency transitively, copies each package into
`vendor/<name>/`, and writes `freya.lock` with the exact
resolved version and source of each package. Commit both
`freya.toml` and `freya.lock`; `vendor/` is reproducible
from them and may be committed or regenerated.

Import a vendored package by its crate name. Declare the
crate and its modules in the module tree in `build.frey`:

```text
b.crate("greeter", root: "vendor/greeter/src/greeter.frey")
b.pub_module("greeter::util", file: "vendor/greeter/src/util.frey")
```

```text
import greeter as g
import greeter::util as util
```

Crate imports resolve through that declared tree, never
relative to the importing file, so nested modules import
the same crate by the same name and moving a module file
is one `build.frey` edit. Every node names its file
directly; there is no `lib.frey` convention, and a file no
declaration names is not part of the crate. The older
string form, `import "greeter" as g`, searches `vendor/`
beside the importing file and each ancestor directory for
`vendor/greeter/mod.frey`; once `greeter` is declared in
the tree, that form is diagnosed with the crate spelling
to migrate to, and it is ambiguous when a module also
resolves beside the importing file. See
[Modules](../reference/modules.md#crates-and-the-module-tree).

Version constraints are exact (`"1.2.0"`), caret (`"^1.2.0"`,
same major), tilde (`"~1.2.0"`, same major and minor),
minimum (`">=1.2.0"`), or `"*"` for any version. Resolution
picks the highest version satisfying every constraint in the
graph and reports a conflict when none does.

Registry dependencies resolve against `$FREYA_REGISTRY`, a
directory laid out as `<name>/<version>/` containing the
package. The hosted registry protocol mirrors this layout
over HTTPS: `GET /<name>/index.json` lists versions with
their checksums, and `GET /<name>/<version>.tar.gz` serves
the package archive whose SHA-256 the index names. A hosted
registry is infrastructure the project operates separately;
the client resolution, lockfile, and vendoring above are the
same either way.

---

Previous: [Modules and the standard library](modules-and-stdlib.md) |
Next: [Macros](macros.md)
