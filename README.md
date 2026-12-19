# freya

freya is a statically typed programming language implemented in C.
Programs compile to bytecode and run on a stack-based virtual
machine; on x86-64 and ARM64 under Linux, macOS, and Windows,
hot functions compile further to native code with a baseline JIT
(see docs/jit.md). Source files use the `.frey` extension. A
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
freya test examples/testing.frey
freya check examples/hello.frey
freya disasm examples/fib.frey
freya run examples/generics/main.frey
freya run examples/operators.frey
freya run examples/iterators.frey
freya run examples/closures.frey
freya run examples/adapters.frey
freya run examples/core.frey
freya run examples/tuples.frey
freya run examples/propagation.frey
freya run examples/arguments.frey
freya run examples/interpolation.frey
freya run examples/stdlib.frey
freya run examples/stdlib_modules.frey
freya run examples/reexport/main.frey
freya run examples/generators.frey
freya run examples/json.frey
freya run examples/structs.frey
freya run examples/traits.frey
freya run examples/patterns.frey
freya run examples/numeric.frey
freya run examples/unicode.frey
freya run examples/collections.frey
```

`run` type-checks, compiles, and executes `main`;
`freya run --no-jit <file.frey> [args...]` disables the JIT, and
arguments after the script path are available as `std.args()`.
`check` parses and type-checks only. `disasm` prints the compiled
bytecode listing. `test` runs native `test "...":` blocks (see
[docs/testing.md](docs/testing.md)); test blocks are ignored by
`run`, `check`, and `disasm`, and a test file needs no `main`. Exit status is 0 on success (or the `int` returned
by `main`, or the code passed to `std.exit`), 1 on a parse, type, or
runtime error, and 2 on a command-line or file error. Diagnostics have the form `file:line:column: error: message`.

## Building

```sh
cmake --preset release
cmake --build --preset release
ctest --preset release
./build/freya run examples/fib.frey
```

The build is C11 with CMake and needs no other dependency; the
test suite fetches the Unity test framework. Linux, macOS, and
Windows are supported on x86-64 and ARM64, with GCC, Clang, or
MSVC. The baseline JIT compiles native code on x86-64 and ARM64
under Linux, macOS, and Windows; everywhere else the bytecode VM
runs with identical semantics (see [docs/jit.md](docs/jit.md)).
`cmake --install build` installs `bin/freya` and the Freya
standard library under `share/freya/std/`.

## Language summary

- Types: `int` (64-bit), `i32`, `u32`, `u64`, `float` (double),
  `f32`, `bool`, `char` (one Unicode scalar), `string` (valid
  UTF-8, codepoint semantics), `void`, `range`, arrays `T[]`,
  `Map<K, V>`, `Set<T>`, function types `fn(int) -> int`, lazy
  `Iterator<T>`, user `struct` types, and user `enum` types with
  payload variants. `Option<T>`, `Result<T, E>`, `Pair<A, B>`, and
  `JsonValue` are builtin. Sized literals carry a suffix
  (`42i32`, `1.5f32`); arithmetic is checked, with explicit
  `wrapping_add`/`wrapping_sub`/`wrapping_mul` forms. Tuples `(int, string)` are general:
  numeric index `pair.0`, destructuring
  `let (q: int, r: int) = divmod(17, 5)`. An array of functions is written
  `(fn(int) -> int)[]`. `void` is an ordinary type, valid as a
  function return type.
- Generics: `struct Box<T>:`, `enum Shape<T>:`, `impl<T> Repeat<T>:`,
  and `function identity<T>(value: T) -> T:`,
  instantiated with explicit type arguments (`Box<int>`,
  `identity<int>(42)`); there is no type argument inference.
  Traits with bounds (`function describe<T: Show>(...)`), default
  methods, and static dispatch constrain generic code, and the
  builtin `Add`/`Sub`/`Mul`/`Div`/`Mod`/`Neg`/`Eq`/`Ord` traits
  overload operators for user types, `Iterator<Item>` is the
  iteration protocol, and `Hash` bounds map keys and set
  elements. Compilation is by
  monomorphization.
- Modules: `import "math.frey" as math`, declarations private by
  default, `pub` exports, qualified access `math.add(1, 2)`.
  Functions, constants, and type aliases cross modules the same way.
  Import paths are relative to the importing file, except
  `std/<name>.frey` standard library paths; import cycles are
  an error. See [examples/generics/](examples/generics/) and
  [docs/stdlib.md](docs/stdlib.md).
- Parameters may have literal defaults, calls may name arguments
  (`greet(punct: "?")`), and the last parameter may be variadic
  (`values: int...`, collected into an array). Function values
  always take every argument explicitly.
- Strings interpolate scalar expressions: `"hello, {name}!
  n={n + 1}"`, formatted as `print` formats them, with an optional
  `{expr:width.precision}` spec; `{{` is a literal brace. `len`
  counts codepoints; byte access is explicit (`byte_len()`,
  `bytes()`, `byte_at(i)`, `chars()`,
  `std.string_from_bytes(...)`).
- Standard library modules written in Freya ship in `std/` and
  import as `import "std/collections.frey" as collections`
  (collections, strings, math, option, result, iter, json, path,
  testing, random, time); see [docs/stdlib.md](docs/stdlib.md).
  The native `std` namespace needs no import and holds only host
  primitives: file text
  read/write as `Result`, stdin line, argv, env, wall time, sleep,
  seeded random, `std.exit(code)`, and JSON:
  `std.json_parse(text) -> Result<JsonValue, string>` and
  `std.json_stringify(value) -> string` over the builtin
  `JsonValue` enum (`Null`, `Bool`, `Number(float)`, `String`,
  `Array`, `Object(Map<string, JsonValue>)`), with a 128 nesting
  cap in both directions.
- `use math.add` binds an imported declaration locally (with
  optional `as` rename); `pub use math.add` re-exports it so
  importers reach it through this module. Private declarations
  cannot be bound or re-exported.
- Closures: `fn(x: int) -> int => x + 1` or a block lambda ending in
  `end`. Named functions are values (`let f: fn(int) -> int = double`;
  generic functions need explicit type arguments, `identity<int>`).
  Immutable captures copy at creation; `var` captures share one cell,
  so mutation is visible outside and across closures. Closures escape,
  and cycles through closure environments are collected.
- Iterator adapters are lazy methods on arrays, strings, ranges,
  maps, sets, `Iterator<T>`, and user iterators: `map`, `filter`, `take`, `skip`,
  `enumerate`, and `zip` build an `Iterator<T>`; `collect`, `count`,
  `sum`, `any`, `all`, `find`, `for_each`, and `fold`/`reduce` consume it.
  `for` also iterates an `Iterator<T>` directly.
- Generators are explicit: `generator function f(...) ->
  Iterator<T>:` (or a `generator fn` block lambda) suspends at
  `yield value` statements. Calling one runs no body code; it
  returns a lazy shared-cursor `Iterator<T>` that composes with
  `for` and every adapter, so `fibonacci().take(7).sum()`
  terminates on an infinite generator. Bare `return` ends
  iteration, dropping a suspended generator releases its locals,
  and cycles through generator locals are collected.
- Postfix `expr?` propagates `None`/`Err` from the enclosing
  function, which must return a matching `Option`/`Result` type.
  It is written adjacent to its operand (`f()?`); the conditional
  keeps whitespace (`cond ? a : b`).
- Core methods cover `Option`/`Result` (`is_some`, `is_none`,
  `is_ok`, `is_err`, `unwrap_or`, `expect`, `map`, `and_then`),
  arrays (`push`, `pop`, `insert`, `remove`, `contains`, stable
  `sort`, `reverse`, `join`), and strings (`split`, `trim`,
  `starts_with`, `ends_with`, `contains`, `replace`,
  Unicode-aware `upper`/`lower`, `parse_int`, `parse_i32`,
  `parse_u32`, `parse_u64`, `parse_float`, `parse_f32`), and
  collections (`Map` `get`/`insert`/`remove`/`contains`/`keys`/
  `values`/`entries`, `Set` `add`/`remove`/`contains`/
  `elements`, both insertion-ordered shared references with
  literal syntax `Map<string, int> { "a": 1 }`). Mutating array
  methods require a `var` receiver and write back a new array;
  aliases do not observe the mutation. `sort` and `reverse` also
  return the receiver array for chaining.
- Constants (`const LIMIT: int = 100`, literal values only) and
  non-generic type aliases (`type Scores = int[]`) are declarations.
- `let` declares an immutable variable, `var` a mutable one; a `var`
  parameter is a mutable local copy, and `var self` in a method
  writes back to the receiver. Type annotations are required; there
  is no implicit numeric conversion.
- Functions may be called before their definition. A non-void function
  must return on every path.
- Control flow: `if`/`elif`/`else`, `while`, `for x: T in iterable:`
  over arrays, strings, ranges, maps, sets, `Iterator<T>` values
  (including generators), and user iterators, exhaustive
  `match` as expression and statement with nested variant, tuple,
  and struct patterns, guards, literal and range patterns, and
  binding and at-patterns, `break`, `continue`.
- Operators: arithmetic including `**` and floor division `//`,
  bitwise and shift, comparison, `and`/`or`/`not`, ternary
  `cond ? a : b`, membership `in`/`not in`, slicing `a[start..end]`,
  string repeat, compound assignment, and statement `++`/`--`.
  Precedence and semantics are specified in docs/grammar.md.
- Methods live in `impl` blocks; the iterator protocol is an
  `impl Iterator<T> for Type` with a `next(var self)` method
  returning `Option<T>` (an inherent `next` alone does not make a
  type iterable). Structs and enums copy by value; arrays, strings,
  maps, and sets are shared references.
- Memory is reference-counted with automatic cycle collection: heap
  values are released deterministically when their last reference
  goes away, and unreachable reference cycles are reclaimed without
  user action. No weak references are needed for correctness.
- Builtins: `print(value)`, `len(string_array_range_map_or_set)`,
  explicit checked conversions `int(x)`, `i32(x)`, `u32(x)`,
  `u64(x)`, `float(x)`, `f32(x)`, and `char(n)`, `assert(bool)`
  and `assert(bool, string)`, structural
  `assert_eq(actual, expected)` / `assert_ne` and
  `assert_true` / `assert_false` with expected/actual failure
  messages, and math `abs`, `min`, `max`
  (matching numeric types), `sqrt`, `floor`, `ceil`, and `pow`
  (float types).
- Comments start with `#`. Statements end at a newline; an expression
  may continue on the next line after an operator, inside brackets,
  or before a `.method` in a chain.

The full grammar and typing rules are in
[docs/grammar.md](docs/grammar.md), and the bytecode instruction set
is in [docs/bytecode.md](docs/bytecode.md). Runnable examples are in
[examples/](examples/).

## License

Apache-2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE).
