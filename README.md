# Arbiter

Arbiter uses LLVM to select potentially shared allocations and place their objects in CXL memory to reduce cache-coherence costs.

## XIndex / YCSB-A results

**Measured on 2026-12-11.** Each run loads 100M records and replays 400M transactions
with 31 foreground threads and 1 background thread. Results are means of 3 runs
per mode on a Xeon Gold 6548Y+, using CPU/DRAM/CXL nodes 0/0/2.

| Mode | Placement | Throughput (M tx/s) | Mean peak RSS (GiB) |
|---|---|---:|---:|
| Native | Original allocation calls, DRAM | 26.290 | 31.130 |
| Local | Selected objects in DRAM arenas | 27.526 | 31.993 |
| CXL | Selected objects in CXL arenas | 45.075 | 31.993 |

Mean paired throughput changes are **CXL/Local +63.80%** and **CXL/Native +72.05%**.
CXL peak RSS is **0.864 GiB higher than Native**. Throughput covers replay only;
peak RSS covers the whole process. All 9 runs pass state and placement checks.
See [results](docs/results.md) for the measurement details and source data.

## Requirements

| Component | Requirement |
|---|---|
| System | Linux x86-64, DRAM/CXL NUMA nodes, at least 32 logical CPUs on the execution node |
| Build | LLVM/Clang 18, CMake 3.20+, Ninja, C++17 development environment |
| Libraries | libnuma, jemalloc 5, Intel oneMKL headers and libraries |
| Tools | Bash, Python 3, numactl, GNU time, systemd user scopes, Git LFS, zstd |
| Storage | About 26 GB for A traces, plus compressed files and the LFS cache |

Runs use a 64 GiB memory limit with swap disabled. NUMA binding and page-location
queries must be permitted. MKL defaults to `/opt/intel/oneapi/mkl/latest`.

## Run

From the repository root, with dependencies installed:

```sh
export PATH="/usr/lib/llvm-18/bin:$PATH"
numactl --hardware
./scripts/setup-benchmarks.sh
./scripts/run/run-xindex-hitm-seed-replay.sh --check
./scripts/run/run-xindex-a-demo.sh
```

Setup restores inputs and builds the binaries. The demo runs one full Local/CXL
pair on nodes 0/0/2. The [benchmark guide](docs/benchmarks.md) covers repeated runs,
other node settings and the coherence microbenchmark.

## Documentation

| Document | Contents |
|---|---|
| [Overview](docs/overview.md) | Modes and configuration |
| [Architecture](docs/architecture.md) | Compiler and runtime implementation |
| [Benchmarks](docs/benchmarks.md) | Build, run, validation and scripts |
| [Results](docs/results.md) | Results from 2026-12-11 |
