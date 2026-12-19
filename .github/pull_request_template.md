<!--
Branch and commit rules are in CONTRIBUTING.md ("Branch and pull
request workflow"): content-named branch, atomic kernel-style
commits with a Signed-off-by trailer, merge only on a green
CI gate with code-owner approval and resolved conversations.
-->

## What changed

<!-- One or two sentences per logical change. Link the issue this
resolves with "Closes #<number>" when there is one. -->

## Why

<!-- The problem this solves or the behavior it establishes.
For a bug fix, name the root cause, not only the symptom. -->

## How it was verified

<!-- Exact commands and results, not claims. At minimum:
bazel build //... and bazel test //... . Name any new regression
test and show it fails without the fix. -->

- [ ] `bazel build //...` passes
- [ ] `bazel test //...` passes
- [ ] Every bug fix carries a regression test in
      `tests/regressions/` that fails without the fix
- [ ] Documentation and examples updated in the same change when
      behavior, the standard library, or the CLI changed
- [ ] Commits are atomic and kernel-style, each with a
      `Signed-off-by:` trailer
- [ ] No generated files, build output, or unrelated changes are
      included
