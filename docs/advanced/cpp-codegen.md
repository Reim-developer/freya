# C++ code generation

`freya build --target cpp` translates a type-checked Freya
program into a C++20 project with the same observable
behavior as the VM: stdout, stderr, exit status, and runtime
error messages, including the source location of each error.

```sh
freya build --target cpp hello.frey
cmake -S hello-cpp -B hello-cpp/build
cmake --build hello-cpp/build
./hello-cpp/build/hello
```

The default output is a project directory, `<stem>-cpp`
beside the entry file (`hello-cpp/` above). Generation
produces an intermediate target graph first - a runtime
library target, one module library per Freya module, the
executable, and the imported support archive when the
program needs it - and a backend renderer writes the build
file for the explicitly selected backend. CMake is the
default backend; `--backend bazel` renders `BUILD.bazel`
and `MODULE.bazel` from the same graph instead. Backend
selection is always explicit, never inferred from the
environment. `--backend native` executes the same graph
with the native Freya executor instead of rendering a
build file: the artifact lands in `--out-dir` (default
`<stem>-native`), and `--generate-only` writes only the
generated sources the executor's code generation actions
produce. A whole project declares its targets in
`build.frey` instead; see
[Build system](../guide/build-system.md).

```text
hello-cpp/
  CMakeLists.txt            (or BUILD.bazel + MODULE.bazel)
  src/freya_runtime.hpp     runtime template headers
  src/freya_runtime.cpp     runtime library: reactor, pool
  src/freya_program.hpp     generated types and prototypes
  src/module_0_hello.cpp    one translation unit per module
  src/freya_helpers.cpp     generated helpers, registry
  src/main.cpp              entry wrapper
```

Options are explicit: `--out-dir <dir>` selects the project
directory, `--name <name>` the executable and project name
(default: the entry file stem), and `--profile debug` or
`--profile release` (default) the graph profile, which the
CMake backend uses as the default build type and the Bazel
backend as explicit optimization flags. Neither profile
enables link-time code generation: it would re-codegen the
executable target on every relink and defeat the
one-module incremental rebuild. Generation never
runs a build system implicitly: `--configure` additionally
runs the CMake configure step, `--build` also builds, and
`--generator <name>` names the CMake generator for those
steps; with the Bazel backend, `--build` runs
`bazel build` in the generated workspace and
`--configure` is an error, as Bazel has no configure
step. `--kind library` generates a static library rooted
at the entry module's public functions, with no main unit
and no `main` requirement. Exit status is 0 on success,
1 on a parse, type, or
code generation diagnostic, and 2 on a command-line or file
error. No project file is written when generation fails.

The entry file named on the command line is the program
root: every module it imports, transitively, becomes its own
translation unit in the project, so a program whose entry
imports a module that imports another module builds from the
entry file alone. Binary generation requires a reachable
`main` function; library generation roots reachability at
the entry module's public functions. Regenerating after editing one module rewrites
only the files whose content changed, so the build system
recompiles that module's unit and relinks; a no-op
regeneration leaves every timestamp untouched. A changed
generated file is stamped at the next whole second, newer
than every artifact built from its previous content, and
its stamp never moves backwards from an earlier stamp. The
CMake link and archive rules depend on the generated
sources themselves, not only on the objects built from
them: a fast recompile can finish in the same second the
previous executable was linked in, and a build tool
comparing timestamps at second granularity would otherwise
see the new object as no newer than the executable and
skip the relink.

Generation is type-directed, in the style of an AOT compiler
such as Qt's qmltc: each Freya type lowers to a concrete C++
type, each function to one C++ function, and the runtime
support lives in checked-in template headers
(`runtime/cpp/freya_cpp_*.hpp` in the repository, shipped
under `share/freya/cpp/` in the distribution archive with
`freya_cpp_runtime.hpp` as the umbrella header). The
generated project embeds exactly the templates the program
needs, in dependency order, into `src/freya_runtime.hpp`,
each under a banner naming the template; the runtime
library target compiles `src/freya_runtime.cpp`, which
holds the scheduler reactor and the blocking-work pool
definitions. Generated code is readable C++20: RAII values,
shared heap values, closures, and C++20 coroutines for
`async` functions and generators, so standard tools such as
sanitizers and profilers apply directly.

## The single-file form

`--single-file` is the explicit embedding surface: one
self-contained C++20 translation unit, with the runtime
templates and reactor definitions embedded, compiling with
a system C++ compiler and no Freya library.

```sh
freya build --target cpp hello.frey --single-file
c++ -std=c++20 -O2 hello.cpp -o hello
./hello
```

The default output path replaces the `.frey` extension with
`.cpp`, next to the entry file; `-o` selects the output path
explicitly and is accepted only with `--single-file`.
Project options (`--backend`, `--out-dir`, `--name`,
`--configure`, `--build`, `--generator`) are rejected with
`--single-file` instead of being silently ignored. The
embedding API (`freya_embed_generate_cpp`) returns this same
single-file form, unchanged.

- GCC and Clang: `c++ -std=c++20 -O2 program.cpp -o program`.
  On Linux, add `-pthread -ldl` when the toolchain does not
  fold them into libc; both flags are harmless where they
  are not needed.
- MSVC: `cl /std:c++20 /EHsc /O2 program.cpp`.

## The support archive

A program that reaches the `std/crypto` hash functions,
`std/tcp` sockets, `std/tls` server sockets, or
`std/https` requests additionally
links the bundled support archive. In the project form the
graph carries it as an imported target and `freya build`
writes the archive into the project root -
`libfreya_cpp_support_bundle.a`, or
`freya_cpp_support_bundle.lib` on Windows - exactly when the
program reaches those primitives, and never otherwise. In
the single-file form the archive is written beside the
generated file and the generated header prints the compile
command naming that sibling archive and platform libraries
only:

```sh
c++ -std=c++20 -O2 program.cpp \
    libfreya_cpp_support_bundle.a -pthread -ldl -o program
```

With MSVC, link the sibling `freya_cpp_support_bundle.lib`
plus the platform libraries `ws2_32.lib`, `crypt32.lib`, and
`bcrypt.lib`. The archive is built against the static C
runtime, so compile with `/MT`; the generated CMake project
selects the static MSVC runtime itself when the graph needs
the archive:

```bat
cl /std:c++20 /EHsc /O2 /MT program.cpp ^
    freya_cpp_support_bundle.lib ws2_32.lib crypt32.lib ^
    bcrypt.lib
```

The archive is the same engine the VM runs - mbedTLS for TLS
and hashes, nghttp2 for HTTP/2, zlib and brotli for content
encoding, LibTomCrypt for the NTLMv2 proxy primitive - at the
exact versions the support engine was built against, so
results, error messages, and redirect and proxy policy are
identical, and none of that code is hand-rolled. Do not
substitute system copies of its dependencies, whose version
differences change behavior across the boundary. There is no
distribution library path to locate: the archive travels
with the generated project or file, so move them together.
The archive matches the platform and C runtime of the
`freya` binary that wrote it, which is the platform the
generated program is compiled for in this route. In the
single-file form the output path must not be the archive
path itself; `freya build` refuses that collision instead
of letting the two writes destroy each other, and a failed
archive write leaves no generated file claiming a sibling
that is not there.

A host generating through the embedding API gets the same
archive explicitly: `freya_embed_generate_cpp_ex` reports
whether the generated program reaches the support
primitives, and `freya_embed_cpp_support_bundle_copy`
returns the archive bytes to write beside the generated
file under `freya_embed_cpp_support_bundle_filename()`.

Certificate verification is always required for HTTPS; there
is no insecure mode. The trust roots are, in order, an
explicit CA bundle in PEM form when the caller passes one,
the file named by `SSL_CERT_FILE` when set, and the platform
root store. When no roots can be loaded the request fails
instead of falling back.

Optimization level is the user's choice; the release
profile is the recommended setting for shipped binaries. On
Linux with GCC or Clang, adding `-static-libstdc++
-static-libgcc` to a single-file compile links the C++
runtime statically: the binary is larger, and process
startup is faster because the runtime is not loaded
dynamically. The generated file header names this option;
choose it when startup latency matters more than binary
size.

## Async runtime

Generated `async` functions are C++20 coroutines on a
cooperative single-threaded scheduler. The scheduler wait
is a platform reactor in the runtime library: epoll on
Linux, kqueue on macOS and FreeBSD, an I/O completion port
on Windows, and a poll fallback elsewhere. The nearest
timer deadline bounds the wait, so `async::sleep`,
cancellation, and cross-thread completions (channel
handoffs, blocking-pool results) share one scheduler loop
with no polling.

Blocking work that has no readiness form - the HTTP support
engine, whose TLS, redirect, proxy, and HTTP/2 machinery
runs inside one call, and file reads and writes - runs on a
bounded pool of worker threads in the runtime library,
never one thread per request. A request cancelled while it
waits in the pool queue never opens a socket; cancellation
of a running request completes its future first and the
engine result is discarded. No third-party async library
(Asio included) is a dependency of generated code; the
reactor is part of the runtime library, so a generated
project builds with only a C++20 compiler and the selected
build system.

## Supported subset

The target covers the full language as exercised by the example
corpus and the differential test suite:

- scalars (`int`, `i32`, `u32`, `u64`, `float`, `f32`, `bool`,
  `char`), checked arithmetic, and explicit conversions;
- strings with Unicode indexing, slicing, interpolation, and
  the core string methods;
- arrays, maps, and sets with insertion-order iteration;
- structs, enums, tuples, and pattern matching with guards;
- traits, trait objects (`dyn`), supertraits, operator
  overloading, and class sugar including properties;
- closures with captured variables, generics by
  monomorphization, and `Option`/`Result` with `?`;
- generators and iterator adapters, `defer` and `using`
  cleanup on every exit path;
- modules and imports, including the standard library modules
  written in Freya;
- reflection: the type registry, field lookup, dynamic calls,
  and JSON serialization of reflected values;
- `async`/`await` on C++20 coroutines with the cooperative
  scheduler, platform reactor, tasks, cancellation, and
  timers;
- threads and channels with deep-copy message passing;
- FFI: `unsafe extern` declarations, callbacks, and the
  `std/ffi` pointer operations;
- host functions declared in source or registered through
  the embedding API, in the generated form described below;
- `std/crypto` hashes and random bytes, `std/tcp` sockets,
  `std/tls` server sockets, and `std/https` requests, synchronous and asynchronous, including
  sessions, cookie jars, proxies, and mTLS, through the bundled
  support archive described above.

## Unsupported constructs

A construct outside the subset is a compile-time diagnostic
naming the construct; generation never emits silently wrong
code. Only reachable code is diagnosed: importing
`std/crypto` without calling `sha256` builds successfully
and links nothing.

The remaining limits are the language and embedding limits,
shared with the VM: the FFI signature restrictions and the
32-callbacks-in-flight bound of
[FFI and embedding](../guide/ffi-and-embedding.md), the host
value-tree restrictions below, and the recursion and HTTPS
certificate-verification rules of the language itself. Cycle
collection runs at allocation points in both backends, so the
exact statement at which a cyclic generator or future runs its
cleanups can differ between the VM and generated code; acyclic
drops, including suspended generator and future cleanups, are
deterministic and identical.

## Host functions

A program declares its host boundary in source:

```freya check
private host function host_add(x: int, y: int) -> int

private function main() -> void:
    print(host_add(20, 22))
end
```

`freya build --target cpp` generates a wrapper and a
registration slot for every declared host function reachable
from `main`, including a `public` declaration imported from
another module; the slot name is the declared name. A
program that instead registers natives through the embedding
API generates through `freya_embed_generate_cpp`: register
the natives on a VM exactly as for loading, then generate
C++ from source that declares `main`. A declaration and a
registration of the same name and signature are one host
function and generate one slot; a signature mismatch is an
error at generation. An unreachable declaration or
registration generates nothing and is never diagnosed.

The generated program is linked beside a host translation
unit that registers each reachable host function by its
declared name before `main` runs, for example from a static
initializer. In the project form, add the host unit to the
executable target's sources; in the single-file form, compile
it beside the generated file:

```cpp
#include <Freya.h>

static int host_add(void* userdata,
                    const FreyaEmbedValue* args,
                    std::size_t argc,
                    FreyaEmbedValue* result,
                    char* error, std::size_t error_capacity) {
    *result = freya_embed_int(args[0].int_value +
                              args[1].int_value);
    return 0;
}

static int registered = freya_cpp_register_host(
    "host_add", host_add, nullptr);
```

`freya_cpp_register_host` is implemented by the generated
file, not by the embedding library, and is declared in
`Freya.h` beside the value-tree types it uses. It returns 0
on success, 1 for a name no reachable host function has, 2
for a name already registered, and 3 for a null callback.
Registration is explicit: calling a host function nobody
registered is the runtime error `host function is not
registered` at the call site, exactly as in the VM, and a
callback returning nonzero with a message in `error` makes
the call a runtime error at its call site with that
message. A host function used as a value reports callback
failures at the reference site.

Values cross as the embedding trees: void, int, float,
bool, string, array, map, struct, tuple, enum (including
`Option` and `Result`), set, range, and `ptr`, with the
same ownership rules as the VM boundary. An enum tree names
its type and variant and holds the one payload value, or
none for a variant without a payload; a set tree holds its
elements in insertion order; a range tree holds its start,
its end, and its inclusive flag; a `ptr` tree holds the
address bits. Arguments are borrowed for the call; the
callback transfers ownership of its result tree to the
generated program. Strings cross as NUL-terminated text,
trees nested deeper than 64 levels are a runtime error, as
in the VM, and a result tree whose kind or enum variant
does not match the declared type is the runtime error
`embed value kind does not match the declared type` in
both backends. A reachable signature that names execution
state or a synchronized handle instead of data - a
function, a trait object, an iterator, a future or task, a
channel, a join handle, or a callback - is a generation
diagnostic naming the type and the reason, because no tree
a host could construct or inspect denotes such a value in
either backend; pass data, or register a host function and
call it from Freya.

## Memory model

Generated code uses RAII and reference counting, mirroring the
sharing rules of [Memory and sharing](../reference/memory.md):

- Scalars, strings, structs, enums, and tuples are values.
- Arrays, maps, sets, trait objects, closure environments,
  iterator and future state, channels, and captured `mutable var`
  bindings are shared; copying one aliases the same value,
  exactly as in the VM.
- Array mutating methods copy on write when the array is
  aliased, so aliases never observe a `push` through another
  variable, while element assignment writes through the shared
  array.
- Values are released deterministically when the last reference
  drops, and `defer`/`using` cleanups run in
  last-registered-first order on every exit path.

Reference cycles through shared values (for example a struct
whose array field contains the struct itself) are collected,
as in the VM. Every shared value carries a type-directed trace
of the shared references it holds - generated per struct, enum,
and trait-object type, and provided by the runtime templates
for containers, closures, iterators, futures, and channels.
Collection runs at allocation points once enough values have
been allocated since the last cycle, and once more before the
process exits. Acyclic values never wait for collection.

A cycle that passes through a suspended coroutine or
generator frame's locals is collected while the frame is
suspended: generated code registers each frame local that can
hold a shared reference with the frame's trace, so frame
locals are ordinary graph edges, and a suspended frame that
is reachable only through its own locals is garbage like any
other cycle. A frame that is still reachable from a live
value keeps its locals, exactly as a live container keeps
its elements.

Collection also runs while Freya threads and asynchronous
worker threads are active. The trace phase is
stop-the-world: every thread running generated code is a
registered mutator, reaches a safepoint at allocation
points, loop heads, and function entry, and parks while the
collector traces, so reference counts and graph edges are
stable during the trace. Threads blocked in channel, join,
sleep, file, network, FFI, or host-callback waits are in
safe regions and do not delay the trace. Garbage is cleared
after the other threads resume, so deferred cleanups may
allocate, send on channels, or join without deadlocking
against parked threads. Cyclic garbage created inside a
worker thread is therefore collected while other threads
run, not only after they join.

Closure values that cross a thread or channel boundary are
deep-copied, whether the closure is created at the spawn or
send site or stored in a variable, struct, array, map, or
enum first. The captured environment copies as one graph:
mutable capture cells copy as cells, sharing between
captures is preserved, and a recursive closure copies to a
closure that recurses into its own copy, matching the VM.
The receiver never shares the sender's environment; channel
and join handles inside a copied graph still cross by
reference, as in the VM.

## Errors and exit status

Runtime errors print the same `file:line:column: error[E1007]:`
header as the VM and exit with status 1. `main` returning an
`int` sets the exit status, `exit` unwinds through deferred
cleanups, and the 256 nested-call recursion limit applies with
the same message. Program arguments are available through
`args()`, excluding the program name.

---

Previous: [Benchmarks](benchmarks.md) | Next: [Machine description and SIMD kernels](machine.md)
