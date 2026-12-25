# Build system

`build.frey` is a standard requirement: every Freya
project declares its targets in `build.frey`, a Freya
module that imports only `std::build` and returns a
declarative graph. A directory with a `deps.frey`
manifest but no `build.frey` is not a complete project:
`freya build`
without a build file, and `freya pkg add`/`install` in
such a directory, fail with a diagnostic naming the
missing file instead of guessing targets. Single-file
programs need no project: `freya run hello.frey` and
`freya build --target cpp hello.frey` keep working
without one.

`freya new [name]` creates the standard project shape
in `./<name>/`, or in the current directory without a
name: `deps.frey` declaring the package, a
`build.frey` declaring one `freya_binary` target, its
`src/main.frey` entry module, and a `.gitignore` covering
the generated directories (`.freya-daemon/` and
`build/`) when none exists. Migrating an older
package is the same shape by hand: add `build.frey`
declaring the targets the package already builds, with
each entry module named explicitly, and declare the
package and its dependencies in `deps.frey` through
`std/deps` (see [Packages](packages.md)). The same graph builds with three
backends, selected explicitly: CMake (the default), Bazel,
and the native executor written in Freya.

```text
import std::build from std as build

public function targets(b: build::Builder) -> build::Graph:
    b.set_backend(build::Backend::Native)
    b.crate("core", root: "lib/core.frey")
    var core: build::Target = b.freya_library("core", entry: "lib/core.frey")
    var app: build::Target = b.freya_binary("app", entry: "src/main.frey", deps: [":core"])
    var tests: build::Target = b.freya_test("core-tests", entry: "tests/core_test.frey", deps: [":core"])
    return b.graph([core, app, tests])
end
```

```sh
freya build            # build every declared target
freya build app        # one target and its dependencies
freya build --explain  # what would run, and why
./build/app
```

That sequence runs the binary because the graph above
declares the native backend, which executes the action
graph and places artifacts directly in `build/`. The
default backend is CMake, and plain `freya build` with it
only renders the generated CMake project into `build/` --
no binary exists until `freya build --build` also
configures and builds it, which places the binary under
`build/build/` (with a configuration subdirectory on
multi-config generators such as Visual Studio). Select
the native backend in the graph as above, or for one
invocation with `freya build --backend native`, when the
binary itself is the goal.

The module tree is declared in the same graph: `b.crate`
names a crate root file, `b.public_module` a module importable
from outside its crate, and `b.module` a private module.
A module declaration names its files as a list
(`files: ["lib/core/net/tcp.frey", "lib/core/net/http.frey"]`),
and several files form one module with merged declarations
and module-private names across its files. Targets import
crates by name (`import core::net from core as net`),
resolved through the declared tree rather than relative to
the importing file. Every node names its files directly;
there is no `lib.frey` convention. See
[Modules](../reference/modules.md#crates-and-the-module-tree).

Test targets are declared with `b.freya_test(name, entry: ...)`,
one per test module. `freya test` with no path in the project
runs exactly the declared test entries; a `*_test.frey` file in
the project that no target declares is a diagnostic, never a
silent skip. A test target builds no artifact: `freya build`
checks its entry with its test blocks and builds the remaining
targets, selecting a test target to build is a diagnostic
naming `freya test`, and only another test target may depend on
one. See [Native testing](../advanced/testing.md).

`freya build` reads `./build.frey`; `--file <path>` names
another build file, and the project root is the directory
holding it. Generated files and artifacts land in
`build/` under the root, or in `--out-dir <dir>`. Where
the final artifact sits depends on the backend: the
native backend writes a binary to `build/<name>`
(`<name>.exe` on Windows) and a library to
`build/lib<name>.a` (`<name>.lib` with the MSVC
toolchain); the CMake backend renders its project into
`build/` and, under `--build`, builds into `build/build/`,
so the binary is `build/build/<name>` (plus a
configuration subdirectory on multi-config generators);
the Bazel backend renders a workspace into `build/` and
Bazel places its artifacts under that workspace's
`bazel-out/` tree.
`--backend cmake|bazel|native` and `--profile
debug|release` override the graph selection for one
invocation; a target profile declared with `with_profile`
still wins over the graph profile, and a CLI profile
overrides every target.

## Project configuration

`build.frey` is the comprehensive project configuration,
not only a target list. The builder records, and the CLI
overrides for one invocation:

```text
b.set_backend(build::Backend::Native)
b.set_profile(build::Profile::Release)
b.set_toolchain("gnu", cxx: "c++", ar: "ar")
b.set_target_triple("x86_64-linux-gnu")
b.set_sysroot("/opt/sysroot")
b.set_jobs(8)
b.set_cache_dir(".freya-shared-cache")
b.set_hermetic(true)
b.set_remote_cache("https://cache.example.com",
    auth_env: "FREYA_CACHE_TOKEN")
b.set_remote_worker("worker.example.com:4711",
    auth_env: "FREYA_WORKER_TOKEN")
b.set_daemon(true)
b.set_async_runtime("reactor")
```

Targets declare their dependencies, sources, environment,
inputs, and outputs; profiles select optimization per
graph or per target; the toolchain, triple, and sysroot
name the native compiler explicitly; `set_cache_dir`
shares the verified action cache across output
directories and checkouts; hermetic execution (declared
inputs and environment only, explicit argv, no shell) is
the native executor's default mode, declared explicitly
or opted out of with `set_hermetic(false)`;
`set_remote_cache` opts in to a shared HTTP action
cache; `set_remote_worker` opts in to remote execution
on one explicitly addressed worker; and daemon mode
routes builds through a
persistent per-project build daemon, described below.
The graph and target classes are
backend-neutral: async runtime support is selected in
the same config (`reactor` for the platform
epoll/kqueue/IOCP scheduler, `thread-pool` for the
bounded blocking pool), and `build::Backend::JavaScript`
reserves
the JavaScript transpile backend in the same declaration
shape, diagnosed until it ships.

A normal Freya project needs no CMake knowledge: the
default backend renders it, and the native backend needs
no build system at all. The everyday workflow is
`freya new`, `freya run`, `freya build`, and `freya test`.

## Analysis is sandboxed

Analysis runs `targets` in the embedding sandbox with no
file, environment, process, stdin, thread, FFI, or network
capability, an instruction budget, and a memory cap. The
only import a build file may make is `std::build`; host and
extern declarations are rejected. The graph it returns is
therefore a pure function of the build file text.

Every input is declared. There is no glob and no
environment read: declared paths are relative to the
project root, normalized, and may not escape it. A binary
or library target's inputs are its entry module, the
transitive modules that entry imports, its declared
`srcs`, the build file, and `deps.frey` and `freya.lock`
when present. Importing another target's entry module or
declared `srcs` without naming that target in `deps` is an
analysis error. When `deps.frey` declares dependencies,
`freya.lock` must cover every one of them and the
FreyaPackages store must hold each installed package at
its locked hash: run `freya pkg install` first so the
build reads locked, installed sources.

## Backends

The intermediate target graph is the source of truth.
Code generation produces it per Freya target (runtime
library, one module library per Freya module, executable
or static library, imported support archive when needed);
the backends consume the merged graph, so all three build
the same translation units.

The CMake backend writes `CMakeLists.txt` and the
generated sources under `gen/<target>/` in the output
directory. Generation never runs CMake implicitly:
`--configure` runs the configure step into
`<out-dir>/build`, `--build` also builds, and
`--generator <name>` names the CMake generator. Custom
action inputs and outputs are named relative to the
project root from wherever the generated project sits.

The Bazel backend writes `BUILD.bazel` and `MODULE.bazel`
as a self-contained workspace in the output directory,
copying declared custom inputs into it. `--build` runs
`bazel build` in that workspace for the selected target
or `//...`. Bazel has no configure step, so `--configure`
with the Bazel backend is an error. A custom action with
a declared environment has no genrule spelling in this
version; rendering it for Bazel is a diagnostic naming the
native and CMake backends, never a silent drop.

The native backend executes the action graph directly:
one code generation action per Freya target, one compile
action per generated translation unit, and a link or
archive action per target, plus declared custom actions.
The executor logic is Freya code in internal modules
under `std/` running on the VM inside the `freya`
binary; those modules are implementation, not an
importable surface, and importing one is an error naming
`std::build`. The host
supplies only hashing, file movement, and parallel
explicit-argv process execution with captured logs. It is
not built by itself in this version, and generated C++
programs do not depend on it.

## Native execution

Freshness is content, never timestamps. An action key
hashes its kind, argv, declared environment, output
paths, and the SHA-256 of every input, including the
header inputs a previous compile recorded in its depfile
(GNU-style toolchains). State in `<out-dir>/.freya-state`
records each action's key and output hashes. An action
whose key and outputs still match does not run, and an
upstream action that reruns with byte-identical outputs
leaves every downstream key unchanged, so downstream
actions stay fresh: the early cutoff.

Outputs are also stored in a content-addressed action
cache under `<out-dir>/.freya-cache`, or in the shared
cache directory `set_cache_dir` declares (root-relative,
or absolute; `--cache-dir <dir>` overrides it for one
invocation, relative to the working directory). Output
bytes are stored once under their SHA-256; one entry per
action key records the output hashes and the depfile
inputs. Action keys normalize the project root, the
output directory, the cache directory, and the `freya`
executable to placeholders and include the hashes of the
`freya`, compiler, and archiver programs, so the same
action in another checkout, project, or output directory
has the same key and a shared cache restores it without
executing. Blobs and entries are published by atomic
rename, the entry last, so concurrent builds sharing one
cache never expose a partial entry. A deleted output with
unchanged inputs is restored from the cache after every
hash is verified; a corrupted cache entry or blob is a
cache miss and the action reruns and heals the entry, so
stale bytes are never trusted. The shared cache is the
native executor's cache: a graph declaring one still
renders for CMake and Bazel, which manage their own
caches, while a `--cache-dir` override for a non-native
backend is a diagnostic.

## Hermetic execution

Hermetic execution is the native executor's default;
`b.set_hermetic(false)` in `build.frey`, or
`--no-hermetic` for one invocation, opts out explicitly.
A hermetic action does not run in the project root. It
runs in a staging sandbox under
`<out-dir>/.freya-sandbox/`, holding copies of exactly
its declared inputs: inputs under the project root
mirror under `root/`, inputs under the output directory
mirror under `out/`, and the working directory is the
staged root. Argv and environment paths naming the real
root or output directory are rewritten into the sandbox,
and only the declared outputs are copied back; anything
else the action writes is discarded with the sandbox.
Reading an undeclared project file by relative path
fails because the file is not there.

Strict declared dependencies are also verified before
any action runs: argv and the declared environment may
name only declared inputs and outputs inside the
project, and a relative token naming an existing project
file must be declared. A compile whose depfile records
an undeclared project or generated header fails after
the compile, its outputs are removed, and nothing is
cached. The diagnostic names the action and the
undeclared path.

The environment is scrubbed. Every action receives the
deterministic entries `LC_ALL=C`, `TZ=UTC`,
`SOURCE_DATE_EPOCH=0`, and `ZERO_AR_DATE=1`, a named
toolchain allowlist copied from the host (`PATH`,
`FREYA_STD`, `SDKROOT`, `DEVELOPER_DIR`, and on Windows
`INCLUDE`, `LIB`, `LIBPATH`, `SystemRoot`, `windir`,
`ComSpec`, and `PATHEXT`), sandbox `HOME` and `TMPDIR`,
and the action's declared `env` entries, which win by
name. Allowlist values enter the action key, so a
different toolchain environment is a different action.
GNU compiles also take `-ffile-prefix-map` for the root
and output directory and `-Wdate-time`; Linux links take
`-Wl,--build-id=none`; MSVC compiles, links, and
archives take `/Brepro`.

Declared inputs outside the root and output directory
(standard library modules, a sysroot, the toolchain)
stay at their real paths: they are declared, and the
toolchain is explicit configuration. On Linux the child
is additionally confined with Landlock where the kernel
offers it: the sandbox is writable, the system and
toolchain trees and declared external input directories
are readable, the project root itself is not reachable,
and TCP bind and connect are denied where the ABI
supports network rules. On other platforms, and on
Linux kernels without Landlock, the staging sandbox and
strict-deps verification still apply, but an action
naming an absolute undeclared path outside the project
is not stopped by the operating system.

## Remote cache

The remote cache is explicit opt-in, declared in
`build.frey` or for one invocation:

```sh
freya build --remote-cache https://cache.example.com \
    --remote-cache-auth-env FREYA_CACHE_TOKEN
```

For a base URL `<base>`, the entry for action key
`<key>` lives at `<base>/freya-cache/v1/<key>`. The
executor fetches it with `GET` (404 is a miss) before
running an action whose local cache missed, and stores
it with `PUT` after a successful run. The body is a
text bundle: a version line, the action key, the same
meta line as a local cache entry, one line per output
carrying its SHA-256, file mode, and base64 bytes, and a trailer
`sha256` line sealing the whole bundle.

Verification is total before any byte is restored: the
trailer hash, the action key, every output hash against
the entry meta, and the depfile input hashes against
the current tree. A corrupted or inconsistent entry is
a diagnostic and a cache miss, never a restore.
Verified outputs land in the local cache first, so the
restore itself is the local verified path. Any
transport or HTTP failure (an unreachable cache, a
non-404 error status, a missing auth variable) is a
warning, once per build, and the build continues with
the local cache and local execution: the remote cache
fails open, never silently. `--explain` does not
contact the remote cache.

The cache is trusted, and that is a deliberate model,
not an oversight: the bundle hashes are unkeyed and
travel inside the bundle, so they detect corruption,
not a writer who assembles a self-consistent bundle
for a key. Whoever can write the cache, and the cache
service itself, are trusted for the provenance of
restored outputs, exactly as a writer of the local
cache directory is. Share a cache only with writers
whose outputs you would build from. The transport
boundary is enforced: a plaintext `http://` URL to a
non-loopback host is refused, with or without a token,
so neither entries nor the bearer token cross a
network unencrypted where an intermediary could read
or replace them. Use `https://` for a remote cache;
`http://` remains available on loopback, such as
`http://127.0.0.1:4711` for a local cache process.

Authentication is opt-in by name: `auth_env` declares
the environment variable holding the bearer token, and
only then is its value read and sent as an
`Authorization: Bearer` header. The value never enters
the graph, an action key, a log, or a diagnostic. A URL
carrying userinfo credentials is rejected, redirects
are not followed, and no proxy is taken from the
environment. A CLI `--remote-cache` replaces the
declared pair whole, credential included, so a token
declared for one cache is never sent to another.

This is a cache, not remote execution: actions restore
from a verified entry or execute, locally or on a
declared worker. Any HTTP server that stores and
returns the bundle bytes by key can serve as the cache;
it needs no Freya-specific logic beyond `GET` and
`PUT` on the entry path.

## Remote execution

Remote execution is explicit opt-in, declared in
`build.frey` or for one invocation. The worker is a
`freya` process started where the work should run:

```sh
freya build-worker --listen worker.example.com:4711 \
    --auth-env FREYA_WORKER_TOKEN
freya build --remote-worker worker.example.com:4711 \
    --remote-worker-auth-env FREYA_WORKER_TOKEN
```

`--no-remote-worker` disables a declared worker for one
invocation. There is no discovery and no default
address: a worker that is not declared is never
contacted, and `--explain` does not contact the worker.
Remote execution belongs to the native backend, like
hermetic execution and the remote cache.

A hermetic action that misses the local and remote
caches dispatches to the worker over one TCP connection:
its explicit argv, its declared environment, and its
declared inputs, each named by staging path and SHA-256
and verified by the worker before anything runs. The
worker executes the action in a fresh staging sandbox
holding exactly those inputs, with sandbox `HOME` and
`TMPDIR` and the same confinement a local hermetic
action gets, and returns the exit status, the log, and
the declared outputs with their hashes. The client
accepts the response only when the returned outputs
are exactly the declared set and every hash matches
its bytes; an undeclared or escaping output path, a
hash mismatch, a malformed response, or an oversized
frame is rejected before any byte is trusted. Inputs
outside the project root and output directory, such as
standard library modules, travel by content and are
staged on the worker, so code generation reads the
bytes the client hashed. A declared output outside the
root and output directory, a non-hermetic action, and
an action whose inputs exceed the protocol message
bound (one field at most 256 MiB, one message at most
512 MiB) run locally instead.

The program an action names is checked across the
wire: the client sends the SHA-256 of the program as
resolved on its machine, the worker resolves the same
spelling on its side, and a mismatch, or a program the
worker does not have, refuses the action. A code
generation action runs as the worker's own `freya`
under the same hash check. The toolchain and sysroot
behind that program are the worker's: run the same
toolchain versions on both sides. The worker address
is not part of the action key, and a remote result is
recorded and cached exactly like a local one.

Every worker failure fails open to local execution,
never silently and never into a wrong result: an
unreachable or killed worker, a refused token, a
missing auth variable, a refused program, and a
malformed or hostile response each print a warning
naming the worker, the action, and the reason, and the
action executes locally. After a transport or protocol
failure the worker is not contacted again in that
build. An action that runs on the worker and exits
nonzero is a build failure with its log, exactly as
locally; it is not rerun locally. The client prints
`remote <action> via <address>` for each action the
worker ran, and the worker prints each action it
executed. One worker serves one action at a time, and
the client dispatches one action at a time, so remote
execution trades local parallelism for the worker's
machine in this version.

A worker executes the argv it is handed; that is its
purpose, and it is why the listen address is explicit.
A worker refuses to start on a non-loopback listen
address without `--auth-env`: there is no flag to
serve unauthenticated argv execution to a network.
Unauthenticated listening stays available on loopback
(`127.0.0.1`, `::1`, `localhost`) for local use, where
any local process is already inside the boundary.
Authentication is a small first frame the worker
validates, under a total deadline, before reading the
action body; a wrong token, an oversized frame, or a
slow drip is refused without the body. The protocol
carries no transport encryption in this version, so
even with a token the worker belongs on a trusted
network or behind a tunnel. `auth_env` names the
environment variable holding the shared token on both
sides; the value is never declared in `build.frey`,
never enters an action key, a log, or a diagnostic,
and a CLI `--remote-worker` replaces the declared
address and token pair whole, so a token declared for
one worker is never sent to another.
`--listen 127.0.0.1:0` binds an ephemeral loopback
port and prints the address it bound.

Actions run in parallel up to `-j <jobs>` (default 4),
each with an explicit argv and no shell, in the hermetic
sandbox above (or the project root when hermetic
execution is opted out of), with output captured to
`<out-dir>/logs/`. The
first failure terminates the rest of its batch, removes
the failed action's partial outputs, and prints the log.
`compile_commands.json` in the output directory records
every compile action's directory, file, output, and exact
arguments. `--explain` prints each action as `run`,
`may run` (an upstream action may change its inputs),
`restore`, or `fresh`, with the reason, and executes
nothing.

The toolchain is explicit. `--toolchain gnu|msvc`
selects the flag family (MSVC on Windows and GNU
elsewhere by default); `--cxx <program>` and `--ar
<program>` name the compiler and archiver (`c++`/`ar`, or
`cl`/`lib` for MSVC, by default). The GNU toolchain also
takes `--target-triple <triple>` and `--sysroot <path>`
for cross compilation. No compiler is ever selected from
the environment. The debug profile is `-O0` with debug
info (`/Od /Zi` for MSVC); release is `-O2` with `NDEBUG`
(`/O2` for MSVC). MSVC compiles record no depfile in this
version; their header inputs are the generated runtime
and program headers every unit includes.

## Custom actions

A custom action declares its argv, inputs, outputs,
environment, and dependencies:

```text
var gen: build::Target = b.custom_action("gen",
    argv: ["tool", "@input0@", "@output0@"],
    inputs: ["input.txt"],
    outputs: ["generated/out.txt"],
    env: ["MODE=fast"])
```

Argv tokens may contain `@root@`, `@out@`, `@target@`,
`@inputN@`, and `@outputN@`; an unknown or out-of-range
placeholder is an analysis error. Inputs and outputs are
root-relative. An input another custom action produces
orders the actions, and a Freya target may declare a
produced file in `srcs`. On the native backend the
process environment is exactly the declared `env`
entries plus, in hermetic mode, the deterministic base
and toolchain allowlist above; a tool script the action
runs is an input like any other and must be declared.
On CMake the environment is set through `cmake -E env`.
Two actions declaring one output is an analysis error.

## Build daemon

`b.set_daemon(true)` declares daemon mode: `freya build`
routes the build through a persistent build daemon for
the project, starting it when needed. `--daemon` forces
daemon mode for one invocation and `--no-daemon` bypasses
it; `--daemon-idle-seconds <seconds>` sets how long a
daemon started by that invocation waits without a build
before exiting (600 seconds by default). The daemon
serves every backend: it caches the analyzed and prepared
graph across invocations and serves it only while every
file analysis and preparation read - the build file,
`deps.frey`, `freya.lock`, declared modules, entry
modules and their transitive imports, declared sources
and custom inputs, and installed dependencies - still
hashes to the fingerprint taken when the graph was
prepared. Editing any of them re-analyzes on the next
build, so a daemon build is never a stale build. Each
request carries the client's working directory, command
line, and environment. Everything the build writes to
stdout and stderr - progress lines, diagnostics, and the
output of external build tools it runs - streams to the
client as it is produced, stdout to the client's stdout
and stderr to its stderr, in order within each stream and
interleaved between them as received; the exit status
follows when the build finishes, unchanged from a local
build. Native action output keeps its local behavior: it
is captured to the action log and printed to stderr when
the action fails. Forwarding uses fixed-size chunks with
backpressure, so a slow client slows the producer instead
of making the daemon buffer output in memory, and output
is not truncated at a size limit. A tool that buffers its
own output when writing to a pipe still delivers it in
its own flushes. A process the build leaves running with
stdout or stderr open does not hold the client: after the
build returns, forwarding ends once both streams close or
2 seconds pass with no output, and later output from such
a process is discarded. Builds for one project run one at
a time, in arrival order.

The daemon listens on loopback TCP with an ephemeral port
and a random token. Its state lives in
`.freya-daemon/` under the project root: the state file
(port, process id, token, and the `freya` executable that
started it) is owner-readable only where the platform
supports file modes, and a client must present the token,
so another local process cannot issue builds through the
daemon. Authentication is a small first frame the daemon
validates under a total deadline before reading the
request body, and the client sends its working directory,
command line, and environment only after the daemon
answers, so an unauthenticated local peer can neither
make the daemon buffer a large request nor occupy it
with a slow drip. A daemon started by a different
`freya` binary or version is stopped and replaced. Stale state left by a
daemon that died without cleaning up is detected (the
daemon lock is free and nothing answers) and replaced on
the next build; a daemon that holds the lock but does
not answer is a diagnostic naming the state directory,
never a silent local fallback.

`freya daemon status` reports whether a daemon serves
the project (exit status 0 when one is running, 1 when
none is), and `freya daemon stop` ends it cleanly,
waiting for a running build to finish first; both take
`--file <build.frey>` to name a project elsewhere. The
daemon also exits on its own after the idle period, and
when a build finds that `build.frey` no longer declares
daemon mode: that build then runs locally and the daemon
shuts down. Deleting `.freya-daemon/` while no daemon is
running is always safe; the next daemon build recreates
it.

## Scope

This version builds Freya projects only: `freya_binary`,
`freya_library`, `freya_test`, and `custom_action` targets
in one package per build file. General C and C++ targets and
generated Freya sources imported by an entry module
are a later decision, not a silent gap: they are
absent from the surface above.

---

Previous: [Hippo, the testing framework](hippo.md) |
Next: [Installing Freya](install.md)
