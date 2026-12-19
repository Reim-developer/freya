# freya

freya is a statically typed programming language implemented in C.
Programs compile to bytecode and run on a stack-based virtual
machine; on x86-64 Linux, hot scalar functions compile further to
native code with a baseline JIT (see docs/jit.md). Source files use the `.frey` extension. A
program is type-checked before it runs: a type error means nothing
executes.

```text
function greet(name: string) -> void:
	print("hello, " + name)
end

function main() -> void:
	greet("freya")
end
```

Blocks open with a colon and close with `end`. Indentation is for
reading only and carries no meaning.

## Usage

```sh
freya run examples/hello.frey
freya check examples/hello.frey
freya disasm examples/fib.frey
freya run examples/generics/main.frey
```

`run` type-checks, compiles, and executes `main`;
`freya run --no-jit <file.frey>` disables the JIT. `check` parses and
type-checks only. `disasm` prints the compiled bytecode listing. Exit status is 0 on success (or the `int` returned by `main`),
1 on a parse, type, or runtime error, and 2 on a command-line or file
error. Diagnostics have the form `file:line:column: error: message`.

## Building

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build
./build/freya run examples/fib.frey
```

## Language summary

- Types: `int` (64-bit), `float` (double), `bool`, `string`, `void`,
  arrays `T[]`, and user `struct` types. `void` is an ordinary type,
  valid as a function return type.
- Generics: `struct Box<T>:` and `function identity<T>(value: T) -> T:`,
  instantiated with explicit type arguments (`Box<int>`,
  `identity<int>(42)`); there is no type argument inference and no
  constraint or trait system. Compilation is by monomorphization.
- Modules: `import "math.frey" as math`, declarations private by
  default, `pub` exports, qualified access `math.add(1, 2)`. Import
  paths are relative to the importing file; import cycles are an
  error. See [examples/generics/](examples/generics/).
- `let` declares an immutable variable, `var` a mutable one. Type
  annotations are required; there is no implicit numeric conversion.
- Functions may be called before their definition. A non-void function
  must return on every path.
- Control flow: `if`/`elif`/`else`, `while`, `for i: int in 0..10:`
  (upper bound exclusive), `break`, `continue`.
- Structs copy by value; arrays and strings are shared references.
- Memory is reference-counted with automatic cycle collection: heap
  values are released deterministically when their last reference
  goes away, and unreachable reference cycles are reclaimed without
  user action. No weak references are needed for correctness.
- Builtins: `print(value)`, `len(array_or_string)`, `int(float)`, and
  `float(int)`.
- Comments start with `#`. Statements end at a newline; an expression
  may continue on the next line after an operator or inside brackets.

The full grammar and typing rules are in
[docs/grammar.md](docs/grammar.md), and the bytecode instruction set
is in [docs/bytecode.md](docs/bytecode.md). Runnable examples are in
[examples/](examples/).

## License

Apache-2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE).
