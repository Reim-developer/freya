# Packages

A package is a directory with a `deps.frey` manifest and
a `build.frey` declaring its targets; both are standard
requirements, and `freya pkg add`/`install` refuse a
directory missing either one. The manifest is Freya
code, analyzed in the same sandbox as `build.frey`: it
imports only `std/deps`, and analysis runs with no file,
environment, process, or network capability, so the
manifest is a pure function of the `deps.frey` text.
Every dependency names its source kind explicitly --
`path`, `git`, or `registry` -- and declares only the
fields that kind needs:

```text
import "std/deps" as deps

public function manifest(d: deps::Deps) -> deps::Manifest:
    d.package("app", version: "0.1.0")
    var greeter: deps::Dependency = d.path("greeter", "../greeter")
    var helper: deps::Dependency = d.git("helper",
        "https://example.com/helper.git", tag: "v1.0.0")
    var json: deps::Dependency = d.registry("json", "^1.2.0")
    return d.manifest([greeter, helper, json])
end
```

A `path` dependency names the package directory relative
to this package's root. A `git` dependency names the
clone URL and, explicitly, the `tag:` or `rev:` to check
out; naming neither tracks the default branch, and
naming both is rejected. A `registry` dependency names
its version constraint; an unpinned dependency is
written `"*"`, never implied.

`freya new <name>` creates the standard project in
`./<name>/`; bare `freya new` creates it in the current
directory as package `app`: the `deps.frey` manifest, a
`build.frey` declaring one `freya_binary` target named
after the package, and `src/main.frey`.
`freya pkg add <name> [--path <dir> | --git <url> | <constraint>]`
records the dependency in `deps.frey` and installs it.
`freya pkg install` (also `vendor` and `update`) resolves
every dependency transitively, copies each package into
`vendor/<name>/`, and writes `freya.lock`: generated
data, one tab-separated name, version, and source line
per package, with the exact resolved version and source
of each. Commit both `deps.frey` and `freya.lock`;
`vendor/` is reproducible from them and may be committed
or regenerated. Package paths are literal filesystem paths:
spaces, quotes, and other characters the filesystem allows
in a name are never interpreted by a shell, and vendoring
never follows a symlink inside a package tree. A build requires the lock to cover every
dependency `deps.frey` declares and `vendor/<name>` to
hold its sources; a stale lock is an error naming the
dependency, and `freya pkg install` is the fix.

Import a vendored package by its crate name. Declare the
crate and its modules in the module tree in `build.frey`:

```text
b.crate("greeter", root: "vendor/greeter/src/greeter.frey")
b.public_module("greeter::util", file: "vendor/greeter/src/util.frey")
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

A `freya.toml` manifest is no longer read. A directory
carrying one is diagnosed with the migration: declare
the package and its dependencies in `deps.frey` through
`std/deps` and remove `freya.toml`.

---

Previous: [Modules and the standard library](modules-and-stdlib.md) |
Next: [Macros](macros.md)
