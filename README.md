# Freya

Freya is a statically typed programming language implemented in C.
A program is type-checked as a whole before anything runs, compiles
to bytecode for a stack-based virtual machine, and compiles further
to native code with a baseline JIT on x86-64 and ARM64 under Linux,
macOS, and Windows. `freya build --target cpp` also translates a
program to self-contained C++20 source for compilation with a
system C++ compiler. Source files use the `.frey` extension.

Explicitness is the design center: annotations are required, type
arguments are written out, conversions are named calls, absence is
`Option`, failure is `Result`, and mutation rules are visible at the
call site. What the program does is what the source says.

```freya run
function greet(name: string) -> void:
    print("hello, " + name)
end

function main() -> void:
    greet("freya")
end
// output:
// hello, freya
```

Blocks open with a colon and close with `end`. Indentation is for
reading only and carries no meaning.

## Quickstart

```sh
bazel build //:freya
bazel test //...
./bazel-bin/freya run examples/hello.frey
./bazel-bin/freya test examples/testing.frey
```

The build is C11 with Bazel; bazelisk reads the pinned Bazel
version from `.bazelversion`, and the module graph in
`MODULE.bazel` fetches the test framework (Unity) and the other
build dependencies. Linux, macOS, and Windows are supported on
x86-64 and ARM64 with GCC, Clang, or MSVC. `bazel build //:dist`
produces a distribution archive (`bazel-bin/dist.tar.gz`) with
`bin/freya`, the static libraries under `lib/`, the public
header `include/Freya.h`, and the standard library under
`share/freya/std/`.

## Documentation

The documentation is organized as a guide, a language reference, a
standard library reference, and advanced chapters. Start at the
[documentation index](docs/README.md), or go directly to a part:

- [Guide](docs/guide/getting-started.md) - learn Freya in reading
  order: values and control flow, functions and closures, structs,
  enums, and pattern matching, generics and traits, iterators and
  generators, async and await, threads and channels, macros, FFI
  and embedding, errors and testing, modules and the standard
  library.
- [Language reference](docs/reference/lexical.md) - lexical
  structure, types, expressions, statements, declarations, generics,
  traits, classes, modules, memory, errors, and builtins.
- [Standard library](docs/stdlib/index.md) - the language
  builtins in `std`, core methods, and one page per `std/` module:
  collections, strings, math, option, result, iter, json, https,
  reflect, path, random, time, fs, io, async, ffi, env, process,
  crypto, tcp, and testing.
- [Command line reference](docs/cli.md) - `run`, `check`, `disasm`,
  `build`, `test`, `fmt`, `repl`, and `debug`, with flags and exit
  codes.
- [Native testing](docs/advanced/testing.md),
  [Bytecode reference](docs/advanced/bytecode.md),
  [Baseline JIT](docs/advanced/jit.md), and
  [C++ code generation](docs/advanced/cpp-codegen.md) - the
  advanced chapters.

Every Freya example in the documentation is extracted and run or
checked by the test suite, so the output shown is the output
produced. The same Markdown builds as a static book with mdBook
(`mdbook build`, configured by `book.toml`); the Markdown is the
source of truth and reads correctly without the site.

Runnable programs tour one feature each in [examples/](examples/):
`hello`, `fib`, `structs`, `operators`, `iterators`, `closures`,
`adapters`, `core`, `tuples`, `propagation`, `arguments`,
`interpolation`, `stdlib`, `stdlib_modules`, `generators`, `json`,
`traits`, `classes`, `reflection`, `patterns`, `numeric`,
`unicode`, `collections`, `testing`, `async`, `threads`, `ffi`,
`https`, `macros`, `defer`, `word_count`, plus the multi-file
`generics/` and `reexport/`
examples.

## Language at a glance

- Types: `int` (64-bit), `i32`, `u32`, `u64`, `float` (double),
  `f32`, `bool`, `char` (one Unicode scalar), `string` (valid
  UTF-8, codepoint semantics), `void`, `range`, arrays `T[]`,
  `Map<K, V>`, `Set<T>`, tuples, function types `fn(int) -> int`,
  lazy `Iterator<T>`, user `struct` and `enum` types, and builtin
  `Option<T>`, `Result<T, E>`, `Pair<A, B>`, and `JsonValue`.
  Arithmetic is checked, with explicit wrapping forms. There is no
  implicit numeric conversion.
- Generics with explicit type arguments and trait bounds, static
  dispatch, operator overloading through the builtin `Add`, `Sub`,
  `Mul`, `Div`, `Mod`, `Neg`, `Eq`, and `Ord` traits, the
  `Iterator<Item>` protocol, and `Hash` bounds for map keys.
  Compilation is by monomorphization.
- Modules with private-by-default declarations, `pub` exports,
  `use` bindings, and `pub use` re-export. Standard library modules
  ship in `std/`; host access is visible in the imports, and `std`
  itself holds only the language builtins.
- Closures with explicit capture rules, lazy iterator adapters,
  generators with `yield`, exhaustive `match` with nested patterns
  and guards, error propagation with `?`, default, named, and
  variadic arguments, and string interpolation with format specs.
- Native tests: `test "...":` blocks run by `freya test`, with
  structural assertions, setup and teardown, and deterministic
  discovery.
- Memory is reference-counted with automatic cycle collection:
  heap values are released deterministically at their last
  reference, and unreachable cycles are reclaimed without user
  action. No weak references are needed for correctness.

## Contributing

Build, test, and documentation standards are in
[CONTRIBUTING.md](CONTRIBUTING.md).

## License

Apache-2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE).
