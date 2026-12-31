# Build system

`build.frey` declares a Freya project's structure: the
module tree the loader resolves imports through, and the
test targets `freya test` runs. It is a Freya module that
imports only `std::build` and returns a declarative graph.
Freya is VM and JIT only, so the graph declares no
artifacts: programs run with `freya run`, and deployment
ships the interpreter with the program sources. There is
no bytecode file format; bytecode exists only in memory.

A directory with a `deps.frey` manifest but no
`build.frey` is not a complete project: `freya build`
without a build file, and `freya pkg add`/`install` in
such a directory, fail with a diagnostic naming the
missing file instead of guessing project structure.
Single-file programs need no project:
`freya run hello.frey` works without one.

`freya new [name]` creates the standard project shape in
`./<name>/`, or in the current directory without a name:
`deps.frey` declaring the package, a `build.frey`
declaring one test target, its `src/main.frey` entry
module, and a `tests/<name>_test.frey` test module.

```freya check
FROM std IMPORT build

PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:
	b.crate("core", root: "lib/core.frey")
	b.public_module("core::net",
		files: ARRAY "lib/core/net/tcp.frey",
			"lib/core/net/http.frey" END)

	IMMUTABLE VALUE VARIABLE tests: build::Target =
		b.freya_test("core-tests", entry: "tests/core_test.frey")

	RETURN b.graph(ARRAY tests END)
END FUNCTION targets
```

```sh
freya build            # check every declared test target
freya build core-tests # check one declared target
freya test             # run the declared test targets
freya run src/main.frey
```

`freya build` analyzes `build.frey`, validates the module
tree and the package locks, and loads and type-checks
each selected test entry including its test blocks. It
prints one `checked <name> (<entry>)` line per target and
produces no artifact; a project that declares only a
module tree checks the tree and says so. An unknown
positional target is an error naming the target as not
declared. `freya build` reads `./build.frey`;
`--file <path>` names another build file, and the project
root is the directory holding it.

The module tree is declared in the same graph: `b.crate`
names a crate root file, `b.public_module` a module
importable from outside its crate, `b.export_module` a
module other packages may import, and `b.module` a
private module. A module declaration names its files as a
list, and several files form one module with merged
declarations and module-private names across its files.
Imports name a crate and a module in its declared tree
(`FROM core IMPORT net`), resolved through
the declared tree rather than relative to the importing
file. Every node names its files directly; there is no
`lib.frey` convention. See
[Modules](../reference/modules.md#crates-and-the-module-tree).

Test targets are declared with
`b.freya_test(name, entry: ...)`, one per test module.
`freya test` with no path in the project runs exactly the
declared test entries; a `*_test.frey` file in the project
that no target declares is a diagnostic, never a silent
skip. See [Native testing](../advanced/testing.md).

## Analysis is sandboxed

Analysis runs `targets` in the embedding sandbox with no
file, environment, process, stdin, thread, FFI, or
network capability, an instruction budget, and a memory
cap. The only import a build file may make is
`std::build`; native and foreign declarations are rejected.
The graph it returns is therefore a pure function of the
build file text.

Every input is declared. There is no glob and no
environment read: declared paths are relative to the
project root, normalized, and may not escape it. When
`deps.frey` declares dependencies, `freya.lock` must cover
every one of them and the FreyaPackages store must hold
each installed package at its locked hash: run
`freya pkg install` first so the check reads locked,
installed sources.

## Deployment

A Freya program deploys as its sources plus the Freya
interpreter: install Freya on the target machine, ship
the project directory, and run the entry module with
`freya run`. The standard library ships with the
interpreter, and packages install through
`freya pkg install` from `deps.frey` and `freya.lock`.
Bytecode is compiled in memory on each run and is never
written to a file, so there is no separate compiled
artifact to ship or keep in sync with the interpreter
version.

---

Previous: [Hippo, the testing framework](hippo.md) |
Next: [Installing Freya](install.md)
