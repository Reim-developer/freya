# std/build

The declarative build graph a `build.frey` file returns.
Import with `import std::build from std as build`. It is the only
module a build file may import; analysis runs in a sandbox
with no file, environment, process, or network capability.
The guide is [Build system](../guide/build-system.md).

## Backend

```text
public enum Backend:
    CMake
    Bazel
    Native
    JavaScript
end
```

The build system that consumes the graph. CMake renders
`CMakeLists.txt`, Bazel renders `BUILD.bazel`, and Native
executes the action graph with the Freya executor. The
default is CMake; selection is always explicit, in the
graph or with `--backend`. `JavaScript` reserves the
JavaScript transpile backend and is diagnosed until it
ships.

## Profile

```text
public enum Profile:
    Debug
    Release
end
```

Debug is `-O0` with debug info (the MSVC spelling is
`/Od /Zi`); Release is `-O2` with `NDEBUG` (`/O2`). The
default is Release.

## Target

One declared target. Construct targets through `Builder`
methods, not literals. `with_profile(profile)` returns the
same target with an explicit profile overriding the graph
profile for that target only.

## Graph

The declarative graph: the selected backend and profile
plus every target to build, assembled by `Builder.graph`.

## Builder

The builder the host hands to `targets`. A build file
receives a `Builder`; it does not construct one.

| Method | Meaning |
| --- | --- |
| `set_backend(backend)` | Select the backend explicitly. |
| `set_profile(profile)` | Select the graph profile. |
| `set_toolchain(kind, cxx: "", ar: "")` | Name the native toolchain explicitly. |
| `set_target_triple(triple)` | Cross-compilation target triple (GNU toolchain). |
| `set_sysroot(path)` | Cross-compilation sysroot (GNU toolchain). |
| `set_jobs(jobs)` | Parallel native action jobs. |
| `set_cache_dir(dir)` | Shared content-addressed action cache directory, root-relative or absolute; empty keeps the cache under the output directory. |
| `set_hermetic(hermetic)` | Declare hermetic native execution. |
| `set_remote_cache(url, auth_env: "")` | Opt in to the shared HTTP action cache; `auth_env` names the bearer-token variable. |
| `set_remote_worker(address, auth_env: "")` | Opt in to remote execution on the worker at `host:port`; `auth_env` names the shared-token variable. |
| `set_daemon(daemon)` | Declare daemon mode. |
| `set_async_runtime(runtime)` | Select `"reactor"` or `"thread-pool"` async support. |
| `crate(name, root:)` | Declare a crate root file. |
| `public_module(path, files:)` | Declare a public module in the tree; the files list names every file of the module. |
| `module(path, files:)` | Declare a private module in the tree; the files list names every file of the module. |
| `freya_binary(name, entry, deps: [], srcs: [])` | An executable from a Freya entry module with a `main` function. |
| `freya_library(name, entry, deps: [], srcs: [])` | A static library rooted at the entry module's public functions; no `main` is required or generated. |
| `freya_test(name, entry, deps: [], srcs: [])` | A native test target: `freya test` in the project runs the entry module's test blocks; `freya build` checks the entry and builds no artifact for it. |
| `custom_action(name, argv, inputs: [], outputs: [], env: [], deps: [])` | An explicit argv, never a shell, with every input and output declared and the environment named as `NAME=value` entries. |
| `graph(targets)` | Assemble the graph from declared targets. |

Dependency labels name declared targets in the same build
file: `"core"`, `":core"`, and `"//lib:core"` all resolve
to the target `core` in this version's one-package graph.
Declared paths are relative to the project root and may
not escape it or contain glob characters. Custom argv
tokens may contain `@root@`, `@out@`, `@target@`,
`@inputN@`, and `@outputN@`. Duplicate target names,
unknown or cyclic dependencies, and a custom action
without argv or outputs are analysis errors.

---

Previous: [std/testing](testing.md) |
Next: [std/deps](deps.md)
