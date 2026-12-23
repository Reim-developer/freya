# Contributing to Freya

## Branch and pull request workflow

All work lands on `master` through a branch and a pull request.
`master` is the integration branch: it must always build and pass
`bazel test //...`, and it is never force-pushed or deleted.

### Branches

- One branch per logical change, branched from current `master`.
- Name the branch after its content, in lowercase kebab-case:
  `fix-lexer-unicode-escapes`, `add-map-iteration`,
  `document-jit-limits`. The name says what the change does, not
  how it was produced: no process labels (`feat/`, `chore/`,
  `wip-`), no author or tool names, and no dates or version
  numbers unless the content itself is that release.
- Push the branch once it is created, even before it is finished,
  so the work is backed up and visible. Keep pushing to the same
  branch as it evolves; do not open a second branch for the same
  change.
- Rebase onto `master` to stay current instead of merging
  `master` into the branch, so the branch history stays linear
  and reviewable. Force-pushing your own branch after a rebase is
  expected; force-pushing `master` is not.

### Commits

- Commits are atomic: one logical change per commit, each commit
  building and passing the tests on its own, so any commit can be
  reviewed, reverted, or bisected independently.
- Commit messages are kernel-style: an imperative subject line, a
  body of bullets explaining what changed and why, and a
  `Signed-off-by: Name <email>` trailer certifying that you wrote
  the change or have the right to submit it under the project
  license (the Developer Certificate of Origin).
- Stage explicit paths and read the staged file list
  (`git status`, `git diff --cached --stat`) before committing.
  Generated files, build output, and editor state never ride
  along in a commit.

### Pull requests

- Open the pull request when the branch is stable: it builds,
  `bazel test //...` passes locally, and the change is complete
  enough to review as a whole. A draft pull request is the way to
  get early CI or design feedback before that point.
- The pull request description states what changed, why, and how
  it was verified, following the pull request template. Link the
  issue it resolves, when there is one.
- Review and CI are both merge gates. A pull request merges only
  when the `CI gate` check is green (it aggregates the tier-1 and
  tier-2 platform matrix, the sanitizer jobs, coverage, and the
  documentation checks), a code owner has approved it, every
  review conversation is resolved, and the branch is up to date
  with `master`. A stale approval does not survive new commits:
  pushing after approval requires a fresh review.
- Address review by pushing fixup commits to the same branch,
  then fold them into the atomic commits they belong to before
  merging, so `master` history contains the final atomic commits
  and not the review round-trips.
- Merge with a merge commit or a rebase merge, preserving the
  atomic commits. Squash merging is not used: it destroys the
  atomic history the commit rules above exist to create. Delete
  the branch after merging.

### Issues

Bug reports and feature requests use the issue templates under
`.github/ISSUE_TEMPLATE/`. A bug report carries a minimal
reproducing program, the exact command, the expected and actual
behavior, and the Freya version or commit. Security
vulnerabilities are never filed as public issues; see
`SECURITY.md`.

### Dependencies

Dependabot opens weekly grouped update pull requests for the
Bazel module graph (`MODULE.bazel`) and for GitHub Actions
versions. They go through the same review and `CI gate` as any
other pull request and are never merged on a red or unreviewed
check.

### Releases and tags

Tagging and publishing a release are maintainer decisions, never
a side effect of merging. A release is an annotated `vX.Y.Z` tag
on a `master` commit whose `CI gate` is green. Pushing the tag
runs the release workflow, which builds the distribution archive
for each tier-1 platform and uploads them as draft workflow
artifacts only; it does not publish anything. The maintainer
verifies the artifacts, then publishes the release manually.
Version numbers follow semantic versioning, and the version in
`MODULE.bazel` is bumped in the same change that prepares a
release.

## Building and testing

Bazel is the only build system. Install bazelisk (it reads the
pinned Bazel version from `.bazelversion`) and a C compiler, then:

```sh
bazel build //...
bazel test //...
./bazel-bin/freya run examples/hello.frey
```

The same commands work on Linux, macOS, and Windows; on Windows
they run from a Developer PowerShell or any shell with MSVC on
the path. The build is C11. Dependencies are declared in
`MODULE.bazel` (Bzlmod) and fetched by Bazel: rules_cc,
rules_python (the end-to-end and documentation test drivers run
on a hermetic Python), rules_pkg (the distribution archive),
platforms, hermetic_cc_toolchain (cross-compilation, below),
yyjson (the native JSON parser and stringifier), mbedTLS (TLS),
nghttp2 (HTTP/2), zlib and brotli (content encoding), and Unity, the
C test framework, as a pinned archive.

Named configurations live in `.bazelrc`:

```sh
bazel build --config=release //...   # optimized
bazel test --config=debug //...      # debug
bazel test --config=asan //...       # ASan + UBSan (GCC/Clang)
bazel test --config=ubsan //...      # UBSan only (GCC/Clang)
bazel coverage --config=coverage //...  # gcov coverage (GCC/Clang)
bazel build --config=fuzz //:fuzz_frontend  # libFuzzer (Clang)
```

Without `--config=fuzz`, each fuzz target is a standalone
corpus driver with the same entry point libFuzzer calls, so
the checked-in corpora replay on any compiler:
`bazel-bin/fuzz_frontend fuzz/corpus/*.frey`. There is one
target per untrusted-input surface, each with its own corpus
directory: `fuzz_frontend` (lexer, parser, checker,
compiler), `fuzz_vm` (loader plus sandboxed execution under
an instruction budget, a memory cap, and no capabilities),
`fuzz_sandbox` (`build.frey` and `deps.frey` declarative
analysis), `fuzz_http` (response framing, URL, and proxy
parsing), and `fuzz_lsp` (Content-Length framing and
JSON-RPC parameters). `//:fuzz_replay` runs every corpus
through its harness in the ordinary suite, so the sanitizer
configurations cover every surface deterministically; the
scheduled libFuzzer workflow is the exploratory half. A
crash found by either becomes a numbered regression with
the seed checked into the corpus.

The test suite is layered by what each layer can catch:

- Unit tests (`tests/test_*.c`, Unity) over the public
  internal headers, including `test_hostile.c`: hostile
  inputs across the lexer, parser, checker, VM, and std
  boundaries, asserting exit status and output, never
  diagnostic wording.
- Property-based and statistical tests
  (`tests/test_property.c`): seeded generation of programs
  and inputs checked against an independent oracle, with
  greedy shrinking of a failing case, in the QuickCheck
  tradition. Seeds are fixed constants, so a failure
  replays byte for byte; statistical assertions (uniformity
  of `std/random`, shuffle fairness) state their
  significance level and use fixed seeds, so they cannot
  flake.
- Numbered regressions (`tests/regressions/`), one per bug,
  teeth-verified: failing without the fix, passing with it.
- End-to-end and differential suites driving the real
  binary, and `//:archive_smoke`, which extracts the
  distribution archive and runs the installed binary in
  both shipped layouts (archive `bin/` and MSI install
  root, each beside `share/freya/std`) with `FREYA_STD`
  unset and empty, including `freya new` and `freya build`
  on a scaffolded project. The Windows MSI smoke script
  (`packaging/windows/smoke-msi.ps1`) runs the same checks
  against a real install in both scopes.

Coverage is gcov through Bazel:

```sh
bazel coverage --config=coverage --repo_env=CC=gcc //...
python3 tools/coverage_gate.py \
    bazel-out/_coverage/_coverage_report.dat
```

The gate reports line coverage of `src/` and `include/`
only; tests, examples, fuzz and benchmark sources, and
generated code are excluded explicitly in the script, so
the percentage cannot be inflated by covering tests with
tests. The floor in the script ratchets toward the 80-85%
band: it starts at the measured baseline, moves up in the
commit that earns the coverage, and a tracefile with no
implementation records fails instead of passing empty.

`bazel build //:dist` produces the distribution archive
(`bazel-bin/dist.tar.gz`): `bin/freya`, the static libraries
under `lib/`, the public headers under `include/freya/`, and the
Freya standard library under `share/freya/std/`, which is one of
the locations `import "std/<name>.frey"` searches. Under
`bazel run` and `bazel test` the standard library travels with
the binary as runfiles, so std imports resolve from any working
directory.

Every bug fix carries a regression test that fails without the fix
and passes with it. Examples in `examples/` are small self-contained
programs, verified to compile and run in the end-to-end suite.

## Supported platforms

Platform support is tiered, in the shape of Rust's target tiers.
Continuous integration enforces exactly what each tier promises;
a target moves up a tier only when its CI job does.

Tier 1: built and tested natively on every change. A tier-1
failure blocks merging.

| Target | Compilers |
| --- | --- |
| Linux x86-64 | GCC, Clang |
| Linux ARM64 | GCC, Clang |
| macOS ARM64 | Clang |
| macOS x86-64 | Clang |
| Windows x86-64 | MSVC |
| Windows ARM64 | MSVC |

Tier 2: cross-compiled on every change and tested under qemu
user emulation. The musl toolchains come from
hermetic_cc_toolchain (zig cc); armv7 and riscv64 use the system
cross GCC (`gcc-arm-linux-gnueabihf`, `gcc-riscv64-linux-gnu` on
Ubuntu) through the toolchain definitions in `toolchains/`. The
configs select them explicitly, so native builds always use the
host compiler:

```sh
bazel build --config=linux_armv7 //:freya
bazel build --config=linux_riscv64 //:freya
bazel build --config=linux_amd64_musl //:freya
bazel build --config=linux_arm64_musl //:freya
```

| Target | Config | Tested |
| --- | --- | --- |
| Linux armv7 (glibc) | `linux_armv7` | qemu-arm |
| Linux riscv64 (glibc) | `linux_riscv64` | qemu-riscv64 |
| Linux x86-64 (musl) | `linux_amd64_musl` | native |
| Linux ARM64 (musl) | `linux_arm64_musl` | qemu-aarch64 |

Tier 3: build-only, checked when a clean cross target exists and
never blocking. There are no tier-3 targets yet; adding one means
adding its config and CI job in the same change.

## Standard library model

The standard library follows the Python hybrid model. Algorithms
and high-level API are written in Freya under `std/*.frey`, where
they are readable, testable with the native test runner, and free
of native-code risk. Hot paths are native C, exposed to Freya
through a typed stub: a `.typed.frey` companion whose typed
declarations are the user-facing surface of the native code.
The loader merges `<name>.frey` and `<name>.typed.frey` into
the one module users import as `std/<name>`; users never name
the companion file, and a declaration defined in both files
is an error.

JSON is the first example. Parsing and stringifying run in
yyjson (a Bzlmod dependency, never copied source) behind the
`json::parse` and `json::stringify` primitives, with a thin
C wrapper preserving Freya semantics: the 128 nesting cap,
duplicate keys taking the last value at the first position,
numbers as `float` with their precision limits, and explicit
byte offsets in parse errors. `std/json::typed.frey` declares
that native surface and `std/json.frey` holds the high-level
helpers written in Freya; `import "std/json"` merges both. A
new native hot path follows the same shape: native
implementation, `.typed.frey` companion, Freya helpers on top,
and differential tests against the behavior it replaces.

## Architecture

The implementation is a set of static library targets with an
acyclic dependency graph. Public headers live in `include/freya/`
and are included as `"freya/<name>.h"`; internal headers stay
private under `src/`. The `freya` executable is a thin command
dispatch over the libraries.

```text
freya_core_asm  per-target assembly kernels (UTF-8 count and
                offset, ASCII case, byte-pair search)
freya_core      -> freya_core_asm
                (arena, diagnostics, type kinds)
freya_parser    -> freya_lexer        (AST and parser)
freya_checker   -> freya_parser
freya_runtime   -> freya_parser       (values and cycle GC;
                       heap values reference AST declarations)
freya_bytecode  -> freya_parser, freya_runtime
freya_compiler  -> freya_bytecode
freya_loader    -> freya_parser       (module loading)
freya_vm        -> freya_bytecode
freya_jit       -> freya_vm
freya_testing   -> freya_checker, freya_compiler, freya_loader,
                   freya_vm, freya_jit (private; the test runner)
freya_tools     -> freya_checker, freya_compiler, freya_jit,
                   freya_lexer, freya_loader, freya_vm
                   (the fmt, repl, and debug commands)
freya (CLI)     -> freya_checker, freya_compiler, freya_loader,
                   freya_vm, freya_jit, freya_testing, freya_tools
```

`freya_core_asm` holds the per-target assembly kernels; a target
with no kernel uses the portable C implementation in `freya_core`.
A kernel earns its place with a measured gain on a hot path
against the portable implementation, ships for x86-64, ARM64,
and Windows x86-64 (MASM) together, and is differential-tested
against its fallback.
An arrow points from a target to the targets it links. No cycles:
the VM/JIT edge runs one way, because JIT runtime helpers call VM
opcode handlers while the VM reaches native compilation only
through the `FreyaJitInterface` table the embedder supplies in
`FreyaVmOptions` (`freya_jit_interface()`, or NULL for VM-only
execution with identical semantics). Each target is one
`cc_library` in `BUILD.bazel` with its own public header; the
CLI is the `//:freya` `cc_binary`, the unit tests are `cc_test`
targets, and the end-to-end, documentation-example, and
standard-library native tests are `py_test` targets driving the
real binary.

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
  classes, modules, memory, errors, and builtins. A behavior that
  matters for correctness is specified here, once.
- `docs/stdlib/` documents the standard library: an overview, the
  language builtins in `std`, core methods, and one page per `std/`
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
`tests/docs_check.py` (the `//:docs_examples` test) extracts and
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
