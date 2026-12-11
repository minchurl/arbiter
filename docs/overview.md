# Overview

Arbiter selects heap allocation sites at compile time. At runtime, objects from
those sites use jemalloc arenas bound to a target NUMA node. Selection uses
static evidence of pointer escape, synchronization, worker reachability and size.

## Modes

| Mode | Allocation | Placement |
|---|---|---|
| Native | Original calls | Ordinary process memory policy |
| Local | Arbiter calls | Local DRAM |
| CXL | Same binary as Local | CXL memory |

All modes link jemalloc. Local/Native compares rewriting and arena allocation;
CXL/Local compares placement. Unselected objects follow the ordinary memory policy.

## Selection policy

[configs/hitm-seed.config](../configs/hitm-seed.config) defines the policy.
The table omits the `ARBITER_HITM_` prefix.

| Setting | Value | Effect |
|---|---:|---|
| `REQUIRE_ESCAPE`, `REQUIRE_SYNC` | 1 | Require escape and synchronization/mutation evidence |
| `MIN_SCORE`, `SEED_LIMIT` | 5 / 12 | Select up to 12 sites with scores of at least 5 |
| `WEIGHT_ESCAPE_RETURN/STORE/CALL` | 1 each | Score return, pointer-store and call-argument escape |
| `WEIGHT_SYNC_ATOMIC/STORE/INLINE_ASM/FILE` | 1 each | Score synchronization; use file evidence only if function evidence is absent |
| `WEIGHT_WORKER_ENTRY/REACHABLE` | 1 / 2 | Score pthread entry or direct-call reachability |
| `WEIGHT_SIZE`, `LARGE_ALLOCATION_THRESHOLD` | 1 / 128 | Add 1 point for a constant size of at least 128 bytes |
| `INCLUDE_DYNAMIC_SIZE` | 0 | Give no size bonus to dynamic allocations |
| `SEED_SITE_IDS`, `SEED_MAX_ESTIMATED_BYTES` | Empty / 0 | Automatic selection, no static byte budget |

Ties use ascending site ID. Dynamic allocations can still qualify through other
signals. Selection is a static heuristic; it does not use hardware HITM samples.

The XIndex build selects `68,71,74,90,97,98,99,100`; sites `68,71,74` allocate
during full YCSB-A. IDs depend on the build. Check `ycsb_bench.hitm-seed-sites.csv`
after rebuilding. To change weights, pass a separate config through
`ARBITER_HITM_SEED_CONFIG`; the config overrides ambient weight variables.

## Runtime settings

| Variable | Purpose |
|---|---|
| `ARBITER_TARGET_NODE` | NUMA node for selected objects, read once at initialization |
| `ARBITER_ARENA_SLOT_ALIGNMENT` | Minimum object alignment; default 64 bytes |
| `ARBITER_ARENA_REPORT` | Set to 1 for exit-time statistics and page locations; default 0 |

Binding or allocation failures follow the API's failure contract without falling
back to ordinary DRAM. Memory limits are enforced by the runner's cgroup.

## Microbenchmark

[configs/micro.config](../configs/micro.config) uses 64-byte entries and epoch
stores. `ARBITER_MICRO_ENTRY_BYTES=32|64` and `ARBITER_MICRO_EPOCH_STORE=0|1`
control these settings. The current policy selects zero micro allocation sites;
check the decision CSV and `selected-objects.json` when changing the policy.
