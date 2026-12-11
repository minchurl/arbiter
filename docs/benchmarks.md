# Benchmarks

Run commands from the repository root. Dependencies are listed in the
[README](../README.md). Default CPU/DRAM/CXL nodes are 0/0/2.

## Setup

```sh
export LLVM_PREFIX=/usr/lib/llvm-18
export PATH="$LLVM_PREFIX/bin:$PATH"
numactl --hardware
./scripts/setup-benchmarks.sh
```

Setup restores the A traces through Git LFS and builds the compiler, runtime and
XIndex binaries. Use `--no-data` when inputs are already present. Tests are opt-in.

| Variable | Default or purpose |
|---|---|
| `LLVM_PREFIX` | `/usr/lib/llvm-18` |
| `CLANGXX`, `OPT` | LLVM 18 tools for direct builds |
| `ARBITER_BUILD_DIR` | `build-llvm18` |
| `ARBITER_BENCH_BUILD_DIR` | XIndex output: `build/arbiter-bench/xindex` |
| `MKL_INCLUDE_DIR` | `/opt/intel/oneapi/mkl/latest/include` |
| `MKL_LINK_DIR`, `MKL_RUNTIME_DIR` | `/opt/intel/oneapi/mkl/latest/lib` |
| `XINDEX_DATA_DIR` | Directory containing `xindex_load_ycsb_a.dat` and `xindex_transaction_ycsb_a.dat` |

The default input directory is `benchmark/xindex/YCSB/xindex_dat/`. A traces use
about 26 GB, plus compressed files and the LFS cache. The restore script verifies
hashes. The parser skips generator metadata and rejects unsupported transactions.

## XIndex / YCSB-A

```sh
./scripts/run/run-xindex-hitm-seed-replay.sh --check
./scripts/run/run-xindex-a-demo.sh
```

`--check` verifies prerequisites without building or running. The demo runs one
full Local/CXL pair with state checks on nodes 0/0/2. Each process loads 100M
records and replays all 400M transactions with 31 foreground and 1 background
thread, a 64 GiB memory limit and swap disabled.

For three rounds including Native:

```sh
RUN_NATIVE=1 REPEATS=3 XINDEX_VALIDATE=1 \
  ./scripts/run/run-xindex-hitm-seed-replay.sh
./scripts/analysis/summarize-xindex-hitm-seed-result.sh
```

| Option | Effect |
|---|---|
| `--quick` | One full pair; trace size is unchanged |
| `REPEATS` | Pair count; default 4, or 1 with `--quick` |
| `ARBITER_CPU_NODE`, `ARBITER_MEM_NODE`, `ARBITER_TARGET_NODE` | Override CPU, ordinary-memory and CXL nodes |
| `RUN_NATIVE=1`, `XINDEX_VALIDATE=1` | Include Native and enable 4,096-key state checks |
| `BUILD_BENCHMARKS=0` | Reuse existing binaries |
| `ARBITER_HITM_SEED_CONFIG` | Use a separate [selection policy](overview.md) |
| `RESULT_DIR` | Set a new result directory |

Build outputs include binaries, bitcode, the site/decision CSVs and effective
pass options. Run outputs go to timestamped directories under `build/arbiter-bench/`.
The summary script accepts a result directory or reads the latest replay.
Commands for the [2026-12-11 results](results.md) are in the raw archive.

## Coherence microbenchmark

The self-contained experiment has two explicitly named versions:
[original](../experiments/microbenchmark/original.md) preserves the supplied
32-byte-entry, volatile/CAS worker and epoch fetch_add with allocation-only
integration; [modified](../experiments/microbenchmark/modified.md) is the earlier
corrected worker, measured with 64-byte entries and epoch stores. Each document
contains its own settings and results.

```sh
python3 experiments/microbenchmark/build.py
python3 experiments/microbenchmark/run.py original
python3 experiments/microbenchmark/run.py modified
```

Both variants default to a 0, 10, ..., 100% ballast CXL sweep using the same
512-page (2 MiB) weighted placement windows. They use one attempt per condition,
30 seconds, 16 entries and 32 workers. Use `--stripe-pages 0 --percent 0 50`
for the earlier page-interleaved comparison. Change entry count with `--entries`,
or inspect the commands with `--dry-run`. Each invocation writes one JSON file
under `experiments/microbenchmark/build/runs/`.

This explicitly places the table and ballast; it does not exercise automatic
compiler selection. The existing compiler-policy adapter below remains a
separate comparison.

The builder reads `~/microbench/coherence_noise.cpp`, or `MICROBENCH_DIR`, and
applies [scripts/lib/micro/](../scripts/lib/micro/) adapters to a build copy. It requires
`patch` and Python 3.9+.

```sh
./scripts/build/build-micro.sh
./scripts/run/run-micro.py --modes local cxl --rounds 3 --duration 30
python3 scripts/check/test-coherence-adapter.py build/arbiter-bench/micro
```

Defaults are 64-byte entries, epoch stores, 32 workers, 256 entries, 50% reads,
8 GiB ballast and no noise. Without arguments, the runner uses all three modes,
3 rounds and 120 seconds per run. See `--help` for workload and node options.
The current policy selects zero micro allocations; inspect the decision CSV and
`selected-objects.json` before drawing placement conclusions.

## Validation

For compiler/runtime changes, enable the manual checks:

```sh
cmake -S . -B build-llvm18 -DARBITER_BUILD_TESTS=ON
cmake --build build-llvm18
ARBITER_BUILD_DIR=build-llvm18 ./scripts/check/smoke.sh
ARBITER_TARGET_NODE=0 ARBITER_EXPECT_NODE=0 ARBITER_ARENA_REPORT=1 \
  build-llvm18/bin/arbiter-slab-arena-smoke
ARBITER_TARGET_NODE=0 build-llvm18/bin/arbiter-slab-arena-boundary-smoke
ARBITER_TARGET_NODE=0 build-llvm18/bin/arbiter-slab-arena-boundary-smoke --fail-bind
```

The [LLVM fixtures](../tests/llvm/) have separate `RUN` commands. The short XIndex
validator uses 200K load records and 1M transactions; it requires the host's
`.tools/` LLVM installation and GCC 11 header paths. The full validator uses the
complete A trace. Sampled state checks supplement operation counts and page
placement; they are not a full concurrency proof.

## Scripts

`scripts/setup-benchmarks.sh` is the setup entry point. Other scripts are grouped
by purpose; `lib/micro/` contains the microbenchmark patch and helper headers.

| Directory | Script | Purpose |
|---|---|---|
| root | [setup-benchmarks.sh](../scripts/setup-benchmarks.sh) | Restore inputs and build |
| build | [build-xindex-llvm.sh](../scripts/build/build-xindex-llvm.sh) | Build XIndex Native/Arbiter binaries |
| build | [build-micro.sh](../scripts/build/build-micro.sh) | Build the microbenchmark |
| run | [run-xindex-a-demo.sh](../scripts/run/run-xindex-a-demo.sh) | Run one full pair with state checks |
| run | [run-xindex-hitm-seed-replay.sh](../scripts/run/run-xindex-hitm-seed-replay.sh) | Check prerequisites and run repeated comparisons |
| run | [run-protected-hitm-seed-experiment.sh](../scripts/run/run-protected-hitm-seed-experiment.sh) | Apply resource limits and collect results |
| run | [run-xindex-arbiter.sh](../scripts/run/run-xindex-arbiter.sh) | Run one benchmark process |
| run | [run-micro.py](../scripts/run/run-micro.py) | Run micro comparisons and optional perf collection |
| check | [smoke.sh](../scripts/check/smoke.sh) | Check compiler/runtime ABI and failure paths |
| check | [validate-xindex-runtime-correctness.sh](../scripts/check/validate-xindex-runtime-correctness.sh) | Runtime checks and short XIndex validation |
| check | [validate-xindex-runtime-correctness-full.sh](../scripts/check/validate-xindex-runtime-correctness-full.sh) | Full A validation; `RUN_NATIVE=1` adds the baseline |
| check | [test-coherence-adapter.py](../scripts/check/test-coherence-adapter.py) | Check micro operations, versions, locks and epochs |
| data | [restore-xindex-ycsb-data.sh](../scripts/data/restore-xindex-ycsb-data.sh) | Restore and verify traces |
| data | [prepare-xindex-correctness-data.sh](../scripts/data/prepare-xindex-correctness-data.sh) | Prepare short validation inputs |
| analysis | [summarize-xindex-hitm-seed-result.sh](../scripts/analysis/summarize-xindex-hitm-seed-result.sh) | Summarize a run directory |
| lib | [hitm-seed.sh](../scripts/lib/hitm-seed.sh) | Selection and pass options shared by both builders |

[results/xindex/summarize.py](../results/xindex/summarize.py) regenerates the
reported summary tables. Upstream YCSB launchers are in
[bin/ycsb](../benchmark/xindex/YCSB/bin/ycsb) and
[bin/ycsb.sh](../benchmark/xindex/YCSB/bin/ycsb.sh).
