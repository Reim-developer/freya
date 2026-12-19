# Contributing to Freya

## Building and testing

```sh
cmake --preset release
cmake --build --preset release
ctest --preset release
```

The build is C11 with CMake. The test suite fetches the Unity test
framework. A sanitizer build is available for local checking:

```sh
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DFREYA_SANITIZE=ON
cmake --build build-asan --parallel
ctest --test-dir build-asan --output-on-failure
```

Every bug fix carries a regression test that fails without the fix
and passes with it. Examples in `examples/` are small self-contained
programs, verified to compile and run in the end-to-end suite.

Commits are atomic and kernel-style: an imperative subject, a body
of bullets explaining what changed and why, and a `Signed-off-by:`
trailer. Stage explicit paths and read the staged list before
committing.

## Documentation standard

Documentation lives in `docs/` as Markdown and is organized in four
parts. The structure follows the shape of the Rust and Python
documentation: a tutorial guide, a language reference, a library
reference, and advanced chapters.

- `docs/README.md` is the index and the book introduction.
  `docs/SUMMARY.md` is the mdBook table of contents. Every page is
  listed in both, in the same order, and carries Previous/Next
  navigation links at the foot.
- `docs/guide/` teaches the language in reading order, one concept
  per chapter, each with runnable examples. Guide prose explains
  and motivates; it does not restate every rule.
- `docs/reference/` states the exact rules: lexical structure,
  types, expressions, statements, declarations, generics, traits,
  modules, memory, errors, and builtins. A behavior that matters
  for correctness is specified here, once.
- `docs/stdlib/` documents the standard library: an overview, the
  native `std` namespace, core methods, and one page per `std/`
  module with signatures, semantics, complexity where it matters,
  and a verified example. A new standard library function is not
  done until its module page lists it.
- `docs/cli.md` is the command line reference: commands, flags, and
  exit codes.
- `docs/advanced/` covers native testing, the bytecode instruction
  set, and the baseline JIT.

The same Markdown builds as a static book with mdBook:

```sh
mdbook build
```

`book.toml` at the repository root configures the book with `docs/`
as its source. The Markdown is the source of truth and must read
correctly on its own: relative links, no site-only markup, and no
links from book pages to files outside `docs/` (name such paths as
code text instead).

### Verified examples

Every Freya code block in `README.md`, `CONTRIBUTING.md`, and
`docs/` declares how it is checked in its fence info string, and
`tests/docs_check.py` (the `docs_examples` ctest) extracts and
verifies each one with the real binary:

- `freya run` is a complete program. A `# output:` section at the
  end of the block gives the exact stdout, one `# ` line per output
  line; `# output: (none)` declares empty output.
- `freya check` is declarations or a program that must type-check.
  An empty `main` is added when the block declares none, so
  declaration fragments are checked as written.
- `freya compile-error` must fail checking, and a `# error:` line
  gives a required diagnostic substring.
- `freya runtime-error` must fail at runtime, likewise; an
  `# output:` section, when present, pins stdout before the error.
- `freya test` is a native test file that must pass.
  `# output-contains:` lines, when present, must appear in stdout.
- Multi-file examples use a group: companion blocks are marked
  `freya file group=<name> file=<path>` and the single entry block
  carries the same group and its own file name.

Syntax fragments that are not complete Freya (grammar productions,
command output, usage text) use a `text` fence, never a bare
`freya` fence. Shell commands use a `sh` fence.

The checker also verifies that internal Markdown links and anchors
resolve, that `docs/SUMMARY.md` lists every page, that book pages
carry navigation, and that repo prose uses ASCII quotes and
hyphens. Documentation claims must match actual behavior: when a
claim is uncertain, run the binary and write what it does. A
documentation change that alters an example output updates the
`# output:` section in the same commit.

### Style

- Formal reference prose, no storytelling, no internal workflow
  content, and no measured performance numbers in the docs.
- Headings are sentence case. Each fact appears in one place; other
  pages link to it instead of repeating it.
- ASCII quotes and hyphen-minus only, except where a character is
  itself data (for example a Unicode string in an example).
- Code identifiers, comments, and test names are in English.
