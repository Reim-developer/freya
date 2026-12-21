# C++ code generation

`freya build --target cpp` translates a type-checked Freya
program into one self-contained C++20 translation unit. The
generated file compiles with a system C++ compiler into a native
executable with the same observable behavior as the VM: stdout,
stderr, exit status, and runtime error messages, including the
source location of each error.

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

## Compiling the generated code

The generated file needs a C++20 compiler and nothing else: the
Freya C++ runtime template headers (shipped under
`share/freya/cpp/` in the distribution archive, with
`freya_cpp_runtime.hpp` as the umbrella header) are embedded
into the output in dependency order, each under a banner naming
the template, so there is no library to locate or link beyond
the platform C and C++ runtimes.

- GCC and Clang: `c++ -std=c++20 -O2 program.cpp -o program`.
  On Linux, add `-pthread -ldl` when the toolchain does not fold
  them into libc; both flags are harmless where they are not
  needed.
- MSVC: `cl /std:c++20 /EHsc /O2 program.cpp`.

Optimization level is the user's choice; `-O2` is the
recommended setting for shipped binaries. Generated code is
ordinary C++20 - RAII values, `std::shared_ptr` for shared heap
values, `std::function` closures, and C++20 coroutines for
`async` functions and generators - so standard tools such as
sanitizers and profilers apply directly.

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
  `std/ffi` pointer operations.

## Unsupported constructs

A construct outside the subset is a compile-time diagnostic
naming the construct; generation never emits silently wrong
code. The following standard library surfaces are not available
in generated programs, because a single C++20 file links no TLS,
HTTP, or cryptography library and that code is never
hand-rolled:

- `crypto.sha256` and `crypto.hmac_sha256` (`std/crypto`);
  `crypto.random_bytes` is supported through the operating
  system entropy source;
- TCP sockets (`std/tcp`);
- HTTP and HTTPS requests (`std/https`), including the async
  variants.

Only reachable code is diagnosed: importing `std/crypto`
without calling `sha256` builds successfully. Host functions
registered through the embedding API likewise have no generated
form and are diagnosed when reachable. Programs that need these
surfaces run on the VM.

## Memory model

Generated code uses RAII and reference counting, mirroring the
sharing rules of [Memory and sharing](../reference/memory.md):

- Scalars, strings, structs, enums, and tuples are values.
- Arrays, maps, sets, trait objects, closure environments,
  iterator and future state, channels, and captured `var`
  bindings are shared through `std::shared_ptr`; copying one
  aliases the same value, exactly as in the VM.
- Array mutating methods copy on write when the array is
  aliased, so aliases never observe a `push` through another
  variable, while element assignment writes through the shared
  array.
- Values are released deterministically when the last reference
  drops, and `defer`/`using` cleanups run in
  last-registered-first order on every exit path.

One divergence is documented rather than hidden: reference
cycles through shared values (for example a struct whose array
field contains the struct itself) are collected by the VM's
cycle collector but are not collected in generated code. Cyclic
values leak until process exit; acyclic values are always
released. Programs that build unbounded cyclic garbage should
run on the VM.

Closure values that cross a thread or channel boundary are
deep-copied when the closure is created at the spawn or send
site. A closure stored in a variable first and then sent shares
its captured environment with the sender in generated code,
where the VM deep-copies it; send data, strings, or channels
when isolation matters.

## Errors and exit status

Runtime errors print the same `file:line:column: error[E0000]:`
header as the VM and exit with status 1. `main` returning an
`int` sets the exit status, `std.exit` unwinds through deferred
cleanups, and the 256 nested-call recursion limit applies with
the same message. Program arguments are available through
`std.args()`, excluding the program name.

---

Previous: [Benchmarks](benchmarks.md)
