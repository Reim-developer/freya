# Combinatorial corpus

The corpus is a deterministic case space, not a directory
of committed programs. `generate_corpus.py` defines ten
families as full cross products of feature axes (source,
transform, sink, control, and a boundary value set), for a
space of 67,720,464 cases over 62,736 distinct structures.
A case is addressed by one integer id; the id is permuted
inside its family before mixed-radix decomposition, so a
contiguous shard samples the whole axis space instead of
varying only the fastest axis. The seed is 20261228.
Expected outcomes are computed beside the templates in
Python, never copied from a run.

Inspect the space, one case, or the interaction coverage
of a shard:

    python3 tests/corpus/generate_corpus.py --space
    python3 tests/corpus/generate_corpus.py --case 12345
    python3 tests/corpus/generate_corpus.py --coverage 61440

Run a shard. Generated cases execute in process through
`corpus_runner`, each twice, once with the JIT forced on
and once with it off, compared against the oracle and
against each other. The special families (live
asynchronous sleep, spawn_task, channel, and TCP loopback;
real `LIBRARY "c"` and `LIBRARY "m"` foreign calls; and
the multi-package fixture under `fixtures/packages`,
where the app path-depends on alpha and alpha
path-depends on beta, covering whole-module, declaration,
alias, and re-export import forms) run through the shipped
binary.

    python3 tests/corpus/run_corpus.py ./bazel-bin/freya \
        ./bazel-bin/corpus_runner --count 61440

The default shard is stratified: the count splits evenly
across the ten families, and each family's share starts
with a deterministic covering core before the permuted id
range fills the rest. At 61,440 cases (6,144 per family)
every pair and every triple of structural axis values
interacts in every family: integer triples 6144/6144,
4096/4096, 3072/3072, and 1536/1536; string 1152/1152,
1152/1152, 768/768, and 768/768; boolean 960/960;
float 800/800; container 576/576; sharing 432/432, 288/288, 72/72, and
72/72; trait-sharing 324/324, 216/216, 54/54, and 72/72;
declaration 432/432;
hostile and runtime-error have two structural axes and
cover all 56 and 32 pairs. `--coverage 61440` prints the
exact pair and triple counts per family, and the runner
fails a shard at least that large if coverage regresses.
CI runs that 61,440-case shard on every job that runs the
corpus test. It does not run the whole space.

A local run over one family's raw id range drives the
tens-of-millions scale:

    python3 tests/corpus/run_corpus.py ./bazel-bin/freya \
        ./bazel-bin/corpus_runner --family integer \
        --start 200000 --count 12000000 --no-special

A failure names the case id; `--case <id>` regenerates
the exact program.
