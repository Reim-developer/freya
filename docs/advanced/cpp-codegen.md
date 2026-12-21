# C++ code generation

`freya build --target cpp` translates a type-checked Freya
program into one C++20 translation unit. The generated file
compiles with a system C++ compiler into a native executable
with the same observable behavior as the VM: stdout, stderr,
exit status, and runtime error messages, including the source
location of each error.

```sh
freya build --target cpp hello.frey
c++ -std=c++20 -O2 hello.cpp -o hello
./hello
```

The default output path replaces the `.frey` extension with
`.cpp`, next to the entry file. `-o` selects the output path
explicitly, and `--target=cpp` is accepted as an alternative
spelling. Exit status is 0 on success, 1 on a parse, type, or
code generation diagnostic, and 2 on a command-line or file
error. No output file is written when generation fails.

Generation is type-directed, in the style of an AOT compiler
such as Qt's qmltc: each Freya type lowers to a concrete C++
type, each function to one C++ function, and the runtime
support lives in checked-in template headers
(`runtime/cpp/freya_cpp_*.hpp` in the repository, shipped under
`share/freya/cpp/` in the distribution archive with
`freya_cpp_runtime.hpp` as the umbrella header) that the
generated file embeds in dependency order, each under a banner
naming the template. Generated code is readable C++20: RAII
values, shared heap values, closures, and C++20 coroutines for
`async` functions and generators, so standard tools such as
sanitizers and profilers apply directly.

## Compiling the generated code

A program that stays within the language needs a C++20 compiler
and nothing else; there is no library to locate or link beyond
the platform C and C++ runtimes.

- GCC and Clang: `c++ -std=c++20 -O2 program.cpp -o program`.
  On Linux, add `-pthread -ldl` when the toolchain does not fold
  them into libc; both flags are harmless where they are not
  needed.
- MSVC: `cl /std:c++20 /EHsc /O2 program.cpp`.

A program that reaches the `std/crypto` hash functions,
`std/tcp` sockets, or `std/https` requests additionally links
the Freya C++ support library. The generated header says so
explicitly and prints the link line; a program that reaches
none of those primitives never mentions it. The support
library is the same engine the VM runs - mbedTLS for TLS and
hashes, nghttp2 for HTTP/2, zlib and brotli for content
encoding, LibTomCrypt for the NTLMv2 proxy primitive - so
results, error messages, and redirect and proxy policy are
identical, and none of that code is hand-rolled.

The distribution archive ships the support library and its
dependencies as one bundled archive,
`lib/libfreya_cpp_support_bundle.a`, at the exact versions the
support library was built against. Link that bundle; do not
substitute system copies of its dependencies, whose version
differences change behavior across the boundary.

```sh
c++ -std=c++20 -O2 program.cpp -o program \
    -L<freya>/lib -lfreya_cpp_support_bundle -pthread -ldl
```

With MSVC, link `freya_cpp_support_bundle.lib` from the
distribution `lib` directory plus the platform libraries
`ws2_32.lib`, `crypt32.lib`, and `bcrypt.lib`. The bundle is
built against the static C runtime, so compile with `/MT`:

```bat
cl /std:c++20 /EHsc /O2 /MT program.cpp ^
    /link /LIBPATH:<freya>\lib freya_cpp_support_bundle.lib ^
    ws2_32.lib crypt32.lib bcrypt.lib
```

With Bazel, depend on the support target and the same
dependency set arrives transitively:

```python
cc_binary(
    name = "program",
    srcs = ["program.cpp"],
    deps = ["@freya//:freya_cpp_support"],
)
```

With CMake, name the bundled archive explicitly:

```cmake
add_executable(program program.cpp)
target_compile_features(program PRIVATE cxx_std_20)
target_link_libraries(program PRIVATE
    /path/to/freya/lib/libfreya_cpp_support_bundle.a
    pthread dl)
```

Certificate verification is always required for HTTPS; there
is no insecure mode. The trust roots are, in order, an explicit
CA bundle in PEM form when the caller passes one, the file
named by `SSL_CERT_FILE` when set, and the platform root store.
When no roots can be loaded the request fails instead of
falling back.

Optimization level is the user's choice; `-O2` is the
recommended setting for shipped binaries. On Linux with GCC
or Clang, adding `-static-libstdc++ -static-libgcc` links the
C++ runtime statically: the binary is larger, and process
startup is faster because the runtime is not loaded
dynamically. The generated file header names this option;
choose it when startup latency matters more than binary
size.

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
  scheduler, tasks, cancellation, and timers;
- threads and channels with deep-copy message passing;
- FFI: `unsafe extern` declarations, callbacks, and the
  `std/ffi` pointer operations;
- host functions registered through the embedding API, in
  the generated form described below;
- `std/crypto` hashes and random bytes, `std/tcp` sockets, and
  `std/https` requests, synchronous and asynchronous, including
  sessions, cookie jars, proxies, and mTLS, through the support
  library described above.

## Unsupported constructs

A construct outside the subset is a compile-time diagnostic
naming the construct; generation never emits silently wrong
code. Only reachable code is diagnosed: importing
`std/crypto` without calling `sha256` builds successfully
and links nothing.

## Host functions

A program that calls functions registered through the
embedding API generates through
`freya_embed_generate_cpp` instead of the CLI: register the
natives on a VM exactly as for loading, then generate C++
from source that declares `main`. Every registered native
reachable from `main` becomes a generated wrapper; an
unreachable registration generates nothing and is never
diagnosed.

The generated program is linked beside a host translation
unit that registers each reachable host function by name
before `main` runs, for example from a static initializer:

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
bool, string, array, map, struct, and tuple, with the same
ownership rules as the VM boundary. Arguments are borrowed
for the call; the callback transfers ownership of its
result tree to the generated program. Strings cross as
NUL-terminated text, and trees nested deeper than 64 levels
are a runtime error, as in the VM. A reachable signature
outside the tree types - an `Option`, a set, a function, a
trait object - is a generation diagnostic naming the type,
because such a value has no embedding form in either
backend.

## Memory model

Generated code uses RAII and reference counting, mirroring the
sharing rules of [Memory and sharing](../reference/memory.md):

- Scalars, strings, structs, enums, and tuples are values.
- Arrays, maps, sets, trait objects, closure environments,
  iterator and future state, channels, and captured `var`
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

Two limits are documented rather than hidden:

- A cycle that passes through a suspended coroutine frame's
  locals is rooted by the frame and collected when the frame is
  destroyed, not before. The same holds for a generator frame.
- Collection pauses while Freya threads or asynchronous worker
  threads are active, because another thread may be mutating
  the shared graph; it resumes at the next allocation after
  they finish. Cyclic garbage created entirely inside a worker
  thread is collected after the thread joins or the process
  exits.

Closure values that cross a thread or channel boundary are
deep-copied when the closure is created at the spawn or send
site. A closure stored in a variable first and then sent shares
its captured environment with the sender in generated code,
where the VM deep-copies it; send data, strings, or channels
when isolation matters.

## Errors and exit status

Runtime errors print the same `file:line:column: error[E0000]:`
header as the VM and exit with status 1. `main` returning an
`int` sets the exit status, `exit` unwinds through deferred
cleanups, and the 256 nested-call recursion limit applies with
the same message. Program arguments are available through
`args()`, excluding the program name.

---

Previous: [Benchmarks](benchmarks.md) | Next: [Machine description and SIMD kernels](machine.md)
