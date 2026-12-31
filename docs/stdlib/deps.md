# std/deps

The declarative package manifest a `deps.frey` file
returns. Import with `FROM std IMPORT deps`. It is
the only module a deps file may import; analysis runs in
a sandbox with no file, environment, process, or network
capability, exactly like `build.frey`. The guide is
[Packages](../guide/packages.md).

## Dependency

One declared dependency. Construct dependencies through
`Deps` methods, not literals, so the source kind and its
fields stay consistent. Exactly the fields of the
declared kind are set: `path` for a path dependency,
`git` plus `rev` and `subdir` for a git dependency,
`constraint` for
a registry dependency.

## Manifest

The declarative manifest: the package `name` and
`version` plus the `dependencies` to resolve, assembled
by `Deps.manifest`.

## Deps

The declarator the host hands to `manifest`. A deps file
receives a `Deps`; it does not construct one.

| Method | Meaning |
| --- | --- |
| `package(name, version:)` | Declare the package identity, exactly once. |
| `path(name, path)` | Depend on the package directory at `path`, relative to the package root. |
| `git(name, url, tag: EMPTY STRING, rev: EMPTY STRING, branch: EMPTY STRING, subdir: EMPTY STRING)` | Depend on a git clone, checked out at exactly one named revision -- `tag:`, `rev:`, or `branch:` (naming none or more than one is rejected); `subdir` names the package directory inside the repository, and only it is installed and locked. |
| `registry(name, constraint)` | Depend on a registry package under an explicit version constraint; `"*"` is any version. |
| `manifest(dependencies)` | Assemble the manifest from the declared identity and dependencies. |

Duplicate dependency names, a dependency on the package
itself, a git dependency naming no revision or more
than one of `tag:`, `rev:`, and `branch:`, a malformed
version or constraint, a `subdir` that is not a plain relative path inside the repository
(absolute, `..`, `.`, or `.git` segments, backslashes,
and empty segments are refused), and a dependency
carrying fields of a second source kind are analysis
errors.

---

Previous: [std/build](build.md) |
Next: [Command line reference](../cli.md)
