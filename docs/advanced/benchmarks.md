# Benchmarks

The benchmark suite in `benchmarks/` measures whole programs.
Each benchmark runs as its own process; a timing covers process
start, lexing, parsing, checking, compiling, JIT tiering, and
execution.

## Workloads

| Benchmark | Workload |
| --- | --- |
| `startup` | The smallest useful program; whole-process runs isolate startup and front-end cost. |
| `strings` | Build thousands of words, then repeatedly join, split, count, replace, case-fold, and reverse. |
| `collections` | Map insert, lookup, and update over thousands of string keys, array push and sort, set membership. |
| `json` | Parse and stringify a generated array of a thousand objects, the shape of a typical API response. |
| `asynchronous` | Thousands of spawned tasks yielding and sending over a bounded channel, driven by one `block_on_task`. |

Every program prints a checksum. The runner verifies it on
every run. Changing a workload requires updating its expected
checksum in `benchmarks/run.py` in the same commit.

## Running

With an installed `freya` on the path, run the suite from
the repository checkout:

```sh
python3 benchmarks/run.py
```

Options: `--freya PATH` selects the binary, `--runs N` sets the
number of timed runs, `--warmup N` sets discarded warmup runs,
`--only NAME ...` runs a subset, and `--json` emits JSON for
tooling.

## Methodology

- One warmup run per benchmark is discarded.
- Each timed run is a fresh process.
- The report gives median, minimum, and maximum wall time.
- Compare medians only between runs on the same machine in the
  same session, alternating the two binaries. Absolute numbers
  are not recorded in this repository.
- A change is an improvement only when the median moves by more
  than the run-to-run spread. Otherwise raise `--runs` and
  rerun.
- The suite verifies checksums and does not assert a speed.

`freya bench` repeats one program's `main` in process. It
loads, checks, and compiles the file before timing, then
executes the compiled program once per run on a fresh VM.
Process startup and front-end cost are excluded; JIT
compilation during each run is included. Side effects outside
the VM persist across runs; VM state does not.

---

Previous: [Baseline JIT](jit.md) | Next: [Machine description and SIMD kernels](machine.md)
