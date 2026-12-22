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

Import a vendored package by its package name:

```text
import "greeter" as g
```

The loader searches `vendor/` beside the importing file and
each ancestor directory, so nested modules resolve the same
package. The package module is `vendor/greeter/lib.frey`
(merged with `lib::typed.frey` when present); a submodule
imports as `import "greeter/util" as util`. A file beside the
importing file shadows a vendored package of the same name.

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
