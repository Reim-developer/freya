# Combinatorial corpus

The corpus is a deterministic case space, not a directory
of committed programs. `generate_corpus.py` defines eight
families as full cross products of feature axes (source,
transform, sink, control, and a boundary value set), for a
space of 45,835,920 cases over 42,640 distinct structures.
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
    python3 tests/corpus/generate_corpus.py --coverage 60000

Run a shard. Generated cases execute in process through
`corpus_runner`, each twice, once with the JIT forced on
and once with it off, compared against the oracle and
against each other. The special families (live
asynchronous sleep, spawn, channel, and TCP loopback;
real `LIBRARY "c"` and `LIBRARY "m"` foreign calls; and
the multi-package fixture under `fixtures/packages`,
where the app path-depends on alpha and alpha
path-depends on beta) run through the shipped binary.

    python3 tests/corpus/run_corpus.py ./bazel-bin/freya \
        ./bazel-bin/corpus_runner --count 60000

The default shard is stratified: the count splits evenly
across the eight families. At 60,000 cases every pair of
axis values interacts in every family. Triple interaction
is complete in the float and declaration families and
nearly complete in the integer (2555 of 2560 on its
weakest axis triple) and string (659 of 768) families;
the boolean and container families cover 416 of 960 and
416 of 576 triples. `--coverage 60000` prints the exact
pair and triple counts per family. CI runs that
60,000-case shard on every job that runs the corpus
test. It does not run the whole space.

A local run over one family's raw id range drives the
tens-of-millions scale:

    python3 tests/corpus/run_corpus.py ./bazel-bin/freya \
        ./bazel-bin/corpus_runner --family integer \
        --start 200000 --count 12000000 --no-special

A failure names the case id; `--case <id>` regenerates
the exact program.
