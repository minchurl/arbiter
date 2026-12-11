# Results

**XIndex / YCSB-A — 2026-12-11 (Asia/Seoul).**

## Setup

| Item | Value |
|---|---|
| Host | Xeon Gold 6548Y+; CPU and DRAM node 0, CXL node 2 |
| Software | LLVM 18, jemalloc 5.2.1, [hitm-seed.config](../configs/hitm-seed.config) |
| Input | 100M load records; 400M transactions, approximately 50% reads and 50% updates |
| Threads | 31 foreground + 1 background |
| Repeats | 3 per mode, fresh processes, rotating execution order |
| Memory | 64 GiB process limit, swap disabled |

Local and CXL use the same binary. Runs pass a host-load check before entering
the summary. Build hashes, inputs and acceptance criteria are in the
[manifest](../results/xindex/manifest.json).

## Measurements

| Mode | Mean M tx/s | Minimum–maximum | Mean peak RSS (GiB) | Post-replay RSS (GiB) |
|---|---:|---:|---:|---:|
| Native | 26.290 | 24.879–27.513 | 31.130 | 28.895 |
| Local | 27.526 | 26.869–27.960 | 31.993 | 29.759 |
| CXL | 45.075 | 42.442–47.338 | 31.993 | 29.759 |

Mean paired changes are **CXL/Local +63.80%**, **CXL/Native +72.05%** and
Local/Native +4.91%. These average the ratios within each round.
CXL peak RSS is **0.864 GiB (+2.77%)** higher than Native.

Throughput covers transaction replay. GNU time's peak RSS covers the whole
process. Post-replay RSS comes from one separate diagnostic process per mode.
Whole-process times average 74.91 s Native, 75.12 s Local and 78.00 s CXL.

## Validation

All 9 runs complete 400M operations and match the 4,096-key state digest
`0x7474b8e9d3962859`. All 5,000,778 selected private pages are on the target node,
with zero query errors or allocation fallback. Selected resident memory is
19.076 GiB. All six memory readings report zero swap.

These results cover three runs per mode on one host. Throughput alone does not
establish a reduction in HITM events.

## Files

All files are under [results/xindex/](../results/xindex/).

| File | Contents |
|---|---|
| [runs.csv](../results/xindex/runs.csv) | 9 accepted runs |
| [summary.csv](../results/xindex/summary.csv), [comparisons.csv](../results/xindex/comparisons.csv) | Means, ranges and paired changes |
| [RSS measurements](../results/xindex/rss-snapshots.csv) | Separate RSS/PSS, NUMA placement and swap measurements |
| [selected-sites.csv](../results/xindex/selected-sites.csv) | Allocation decisions |
| [manifest.json](../results/xindex/manifest.json) | Build, inputs, run order and acceptance criteria |
| [raw.tar.gz](../results/xindex/raw.tar.gz) | All attempts, commands, logs, source changes and hashes |
| [summarize.py](../results/xindex/summarize.py), [checksums.sha256](../results/xindex/checksums.sha256) | Summary generation and integrity checks |

```sh
(cd results/xindex && sha256sum -c checksums.sha256)
python3 results/xindex/summarize.py --base results/xindex
```

The summary command rewrites `summary.csv` and `comparisons.csv` from `runs.csv`.
