# Generated end-to-end corpus

28000 Freya programs in fourteen categories, generated
deterministically from structured templates by
`generate_corpus.py`. Each program states its expected
outcome on its first line: exact stdout for a program that
runs, or a stderr substring for a program that must fail.

Run the whole corpus against a built binary:

    python3 tests/corpus/run_corpus.py ./bazel-bin/freya tests/corpus/programs

Run one shard of four:

    python3 tests/corpus/run_corpus.py ./bazel-bin/freya tests/corpus/programs 0/4

Regenerate after changing a template:

    python3 tests/corpus/generate_corpus.py

Categories cover arithmetic, word comparisons, strings and
EMPTY STRING, ARRAY and AT, Map and Set typed empties,
Maybe and Result with nested OF, structures, classes,
generics, Convert and AS, channels, shadow and reference
identity, ANNOTATIONS and DO NOTHING, and hostile programs
that must fail with a plain error.
