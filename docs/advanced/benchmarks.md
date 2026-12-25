# Benchmarks

The benchmark suite in `benchmarks/` measures whole programs,
not micro-kernels. Each benchmark is a Freya program run as its
own process, so a timing covers process start, lexing, parsing,
checking, compiling, JIT tiering, and execution: the cost a
user pays for running a script. A recursive Fibonacci program
is deliberately not in the suite; it measures one call-heavy
shape and says nothing about strings, collections, JSON, async
scheduling, or startup, which is where programs spend time.

## Workloads

| Benchmark | Workload |
| --- | --- |
| `startup` | The smallest useful program; whole-process runs isolate startup and front-end cost. |
| `strings` | Build thousands of words, then repeatedly join, split, count, replace, case-fold, and reverse. |
| `collections` | Map insert, lookup, and update over thousands of string keys, array push and sort, set membership. |
| `json` | Parse and stringify a generated array of a thousand objects, the shape of a typical API response. |
| `async` | Thousands of spawned tasks yielding and sending over a bounded channel, driven by one `block_on`. |

Every program prints a checksum of the work it did. The runner
verifies the checksum on every run, so a fast run that did no
work cannot pass. Changing a workload means updating its
expected checksum in `benchmarks/run.py` in the same commit.

## Running

With an installed `freya` on the path, run the suite from
the repository checkout:

```sh
python3 benchmarks/run.py
```

Options: `--freya PATH` selects the binary, `--runs N` sets the
number of timed runs, `--warmup N` sets discarded warmup runs,
`--only NAME ...` runs a subset, and `--json` emits JSON for
tooling. `--cpp` additionally builds each benchmark through the
[C++ code generation](cpp-codegen.md) target at `-O2` and times
the native binary interleaved with the VM runs in the same
session; the native timing excludes the Freya front-end, which
is the point of that target. On Linux the native binary uses
the documented startup-sensitive link line
(`-static-libstdc++ -static-libgcc`, see
[C++ code generation](cpp-codegen.md)), so the startup
comparison measures the generated program as a user who cares
about startup would ship it.

## Methodology

- One warmup run per benchmark is discarded; it pays page-cache
  and filesystem costs that say nothing about the code.
- Each timed run is a fresh process. Nothing is reused between
  runs, so allocator state, JIT state, and GC state start from
  the same place every time.
- The report is the median and minimum wall time. The median
  resists scheduler noise; the minimum shows the floor when the
  machine is quiet. The maximum is reported so noise is visible
  rather than hidden.
- Compare medians only between runs on the same machine in the
  same session, ideally alternating the two binaries being
  compared. Absolute numbers say nothing across machines, so
  none are recorded in this repository.
- A change is an improvement only when the median moves by more
  than the run-to-run spread on the same machine. When in
  doubt, raise `--runs` and rerun; do not argue from one run.
- Benchmarks are not tests: the suite verifies that the
  programs run and print their checksums, and never asserts a
  speed, because a shared or loaded machine cannot measure one
  honestly.

For in-process repetition of a single program's `main`, the
`freya bench` command exists. It loads, checks, and compiles
the file once, before the clock starts, then executes the
compiled program once per run on a fresh VM. Process startup
and front-end cost (loading, checking, macro and comptime
expansion, bytecode compilation) are excluded; everything a
run itself does is included, JIT compilation of eager `main`
and hot functions included, because each run starts with
empty JIT state. It therefore answers a different question
than this suite: steady execution of one program, not the
whole-process cost of running it. Side effects outside the
VM (files, network, environment) persist across runs exactly
as written; VM state does not.

---

Previous: [Baseline JIT](jit.md) | Next: [C++ code generation](cpp-codegen.md)
