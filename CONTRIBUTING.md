# Contributing to Freya

Thank you for contributing to Freya. This document states how to
build and test the project and the standards a change must meet
before it merges. By contributing, you agree that your contribution
is licensed under the Apache License 2.0 (see [LICENSE](LICENSE)
and [NOTICE](NOTICE)).

## Building and testing

Bazel is the only build system. Install bazelisk, which reads the
pinned Bazel version from `.bazelversion`, and a C11 and C++20
compiler (GCC or Clang on Linux and macOS, MSVC on Windows), then:

```sh
bazel build //...
bazel test //...
./bazel-bin/freya run examples/hello.frey
```

On Windows the binary is `bazel-bin\freya.exe`. Dependencies are
declared in `MODULE.bazel` and fetched by Bazel; nothing else needs
to be installed. Named configurations in `.bazelrc` cover the
common variants:

```sh
bazel build --config=release //...    # optimized
bazel test --config=debug //...       # debug
bazel test --config=asan //...        # ASan + UBSan (GCC/Clang)
bazel test --config=ubsan //...       # UBSan only (GCC/Clang)
bazel coverage --config=coverage //...  # coverage (GCC/Clang)
bazel build --config=fuzz //:fuzz_frontend  # libFuzzer (Clang)
```

Run a single test target by name while iterating, for example
`bazel test //:test_lexer`, but run the full suite before opening a
pull request. The suite includes unit tests, end-to-end tests that
drive the real binary, standard library tests, documentation
example checks, and forced-JIT differential tests that check
the JIT against the virtual machine.

Without `--config=fuzz`, each fuzz target is a standalone
corpus driver with the same entry point libFuzzer calls, so
the checked-in corpora replay on any compiler:
`bazel-bin/fuzz_frontend fuzz/corpus/*.frey`. There is one
target per untrusted-input surface, each with its own corpus
directory: `fuzz_frontend` (lexer, parser, checker,
compiler), `fuzz_vm` (loader plus sandboxed execution under
an instruction budget, a memory cap, and no capabilities),
`fuzz_sandbox` (`build.frey` and `deps.frey` declarative
analysis), `fuzz_http` (the wrapper's URL and proxy validation
entry points; URL parsing and response framing are
libcurl's), and `fuzz_lsp` (Content-Length framing and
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
- End-to-end suites and forced-JIT differential suites
  (JIT against virtual machine) driving the real binary,
  and `//:archive_smoke`, which extracts the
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

CI runs the same coverage build and uploads an lcov
summary with every run, so the measured number stays
visible. Coverage is a measurement and audit metric, with
80-85% as the target band; it is not a merge condition,
and no CI step enforces a percentage floor. The local
audit script reports line coverage of `src/` and
`include/` only; tests, examples, fuzz and benchmark
sources, and generated code are excluded explicitly in
the script, so the percentage cannot be inflated by
covering tests with tests. Run it locally or in an audit
to compare a tracefile against the 80% audit threshold
and to name the uncovered areas; a tracefile with no
implementation records fails instead of passing empty.
The coverage config builds with atomic gcov counters
(-fprofile-update=atomic) because the multithreaded tests
otherwise lose counter increments and gcov derives
negative line counts, which lcov 2.x rejects; the audit
script clamps any negative count to uncovered and reports
it, so summarize a local tracefile with the script, not
lcov --summary.

Every bug fix carries a regression test in `tests/regressions/`,
named `NNN_Description.c` with the next free number, that fails
without the fix and passes with it. Every new feature ships a small
self-contained example in `examples/` that compiles and runs in the
end-to-end suite.

## Branch and pull request workflow

All work lands on `master` through a branch and a pull request.
`master` must always build and pass `bazel test //...`.

- One branch per logical change, branched from current `master`,
  named after its content in lowercase kebab-case, for example
  `fix-lexer-unicode-escapes`. No process labels, author or tool
  names, or dates in branch names.
- Commits are atomic: one logical change per commit, each commit
  building and passing the tests on its own. Stage explicit paths
  and read the staged file list before committing; generated files
  and build output never ride along.
- Commit messages are kernel-style: an imperative subject line, a
  body of bullets explaining what changed and why, and a
  `Signed-off-by: Name <email>` trailer certifying that you wrote
  the change or have the right to submit it under the project
  license (the Developer Certificate of Origin).

```text
Reject duplicate module declarations

- The loader accepted a second declaration of the same module
  and silently kept the first, so the program that ran was not
  the program that was written
- Report both declaration sites in the diagnostic; regression
  096 covers the duplicate and the single-declaration case

Signed-off-by: Your Name <you@example.com>
```

- The pull request description states what changed, why, and how
  it was verified, following the pull request template. Link the
  issue it resolves, when there is one. Open a draft pull request
  for early CI or design feedback.
- A pull request merges only when the `CI gate` check is green, a
  code owner has approved it, every review conversation is
  resolved, and the branch is up to date with `master`. Pushing
  after approval requires a fresh review.
- Address review on the same branch and fold fixups into the
  atomic commits they belong to before merging. Merge with a merge
  commit or a rebase merge, preserving the atomic commits; squash
  merging is not used. Delete the branch after merging.

## Code and documentation standards

- Identifiers, comments, and test names are in English. Follow the
  style of the surrounding code; prefer the standard library and
  existing utilities over hand-rolled equivalents.
- Documentation is formal reference prose: no storytelling, no
  internal workflow content, and no measured performance numbers.
  Headings are sentence case, each fact appears in one place, and
  prose uses ASCII quotes and hyphen-minus only, except where a
  character is itself data.
- When behavior, the standard library, or the command line changes,
  the documentation and examples change in the same commit. A new
  standard library function is not done until its page under
  `docs/stdlib/` lists it.
- Every Freya code block in `README.md`, `CONTRIBUTING.md`, and
  `docs/` declares how it is checked in its fence info string
  (`freya run`, `freya check`, `freya compile-error`,
  `freya runtime-error`, or `freya test`), and
  `bazel test //:docs_examples` verifies each one with the real
  binary. A `freya run` block is followed below the code by a
  Results block giving its exact stdout, and an error block by
  an Error block giving the diagnostic substring. Syntax
  fragments use a `text` fence and shell commands a `sh` fence.
- The documentation builds as a book with `mdbook build`, after
  `npm ci --prefix editors/shiki` installs the Shiki
  preprocessor that highlights Freya code blocks (Node.js 22 or
  later); the Markdown must also read correctly on its own, with
  relative links and no site-only markup.

## Supported platforms

Platform support is tiered, in the shape of Rust's target tiers.
Continuous integration enforces exactly what each tier promises.

Tier 1 is built and tested natively on every change, and a tier-1
failure blocks merging: Linux x86-64 (GCC and Clang), Linux ARM64
(GCC and Clang), macOS ARM64 and x86-64 (Clang), and Windows x86-64
and ARM64 (MSVC).

Tier 2 is cross-compiled on every change and tested under qemu
user emulation: Linux armv7 and riscv64 (glibc) and Linux x86-64
and ARM64 (musl), selected with the `linux_armv7`,
`linux_riscv64`, `linux_amd64_musl`, and `linux_arm64_musl`
configurations in `.bazelrc`. FreeBSD x86-64 is built and tested
in CI as a tier-2 target. A target moves up a tier only when its
CI job does, in the same change.

## Issues

Bug reports and feature requests use the issue templates under
`.github/ISSUE_TEMPLATE/`. A bug report carries a minimal
reproducing program, the exact command, the expected and actual
behavior, and the Freya version or commit. Security vulnerabilities
are never filed as public issues; see `SECURITY.md`.

## Dependencies

Dependencies are declared in `MODULE.bazel` (Bzlmod) and fetched by
Bazel. Library source is never copied into the repository. A new
dependency needs a justification in the pull request: what it
provides, why the standard library or an existing dependency does
not, and its license. Dependabot update pull requests go through
the same review and `CI gate` as any other pull request.
