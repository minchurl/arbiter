# Architecture

Arbiter consists of LLVM passes and a C++ runtime. The compiler selects allocation
sites; the runtime places their objects through NUMA-bound jemalloc arenas.

```mermaid
flowchart LR
    A["Optimized LLVM IR"] --> B["Collect and score sites"]
    B --> C["Rewrite selected calls"]
    C --> D["jemalloc arena → mmap + mbind"]
```

## Compiler

[build-xindex-llvm.sh](../scripts/build/build-xindex-llvm.sh) compiles `ycsb_bench.cpp`
with `-O3`, `-gline-tables-only` and `-march=native`. It emits a Native binary,
LLVM bitcode and an Arbiter binary linked with `libarbiter_runtime.a`.

| Component | Implementation |
|---|---|
| Site discovery | [AllocationSite.cpp](../compiler/llvm/lib/AllocationSite.cpp) classifies allocation/deallocation calls and records IDs, source locations and size expressions |
| Scoring | [HITMRiskScoring.cpp](../compiler/llvm/lib/hitm_seed/HITMRiskScoring.cpp) scores escape, synchronization, worker reachability and size |
| Selection | [HITMSeedPasses.cpp](../compiler/llvm/lib/hitm_seed/HITMSeedPasses.cpp) uses the same selection function for reporting and rewriting |
| Rewrite plan | [RewritePlan.cpp](../compiler/llvm/lib/RewritePlan.cpp) stores selected IDs and enables matching deallocation handling |
| Heap rewriting | [RewriteHeapAllocations.cpp](../compiler/llvm/lib/RewriteHeapAllocations.cpp) replaces selected calls with the runtime ABI |

The pipeline runs `arbiter-report-sites`, `arbiter-report-hitm-seed-sites` and
`arbiter-experiment-hitm-seed-rewrite`. Its decision CSV records `site_id`,
`estimated_bytes`, `score`, `selected` and `reasons`.

Escape follows pointer uses through casts, GEPs and PHIs. Synchronization evidence
comes from the same function, or the same debug source file if function evidence
is absent. Worker reachability follows direct calls from `pthread_create` entry
points. Each signal contributes once. Selection uses the gates and weights in
[overview](overview.md); site IDs depend on the compiled IR.

Selected `malloc`, `calloc` and supported C++ `new` calls receive size, alignment
and site ID arguments. Rewriting preserves return-value uses, debug locations,
operand bundles and allocation `invoke` edges. Unsupported custom and placement-new
signatures stay unchanged. Deallocation rewriting handles `CallInst`.

## Runtime

The ABI is declared in [arbiter_runtime_site.h](../runtime/include/arbiter_runtime_site.h).
[arbiter_runtime_site.cpp](../runtime/src/arbiter_runtime_site.cpp) implements API
semantics; [arbiter_jemalloc_arena.cpp](../runtime/src/arbiter_jemalloc_arena.cpp)
handles allocation and placement.

| Structure | Role |
|---|---|
| `Arena` | Target node, alignment, extent hooks, atomic site array and mapping registry |
| `Site` | Jemalloc arena index and allocation-size metadata |
| `Extent` | Mapping size and arena index, indexed by start address |

1. `arenaAllocate` validates the request and creates a site's arena under `siteMutex` on first use.
2. `mallocx` uses that arena and `MALLOCX_TCACHE_NONE` to keep objects within its placement policy.
3. `mapExtent` obtains an aligned private anonymous mapping and applies `mbind(MPOL_BIND)`.
4. The mapping enters the registry only after binding succeeds. Physical pages follow that policy when accessed.

Jemalloc manages size classes and reuse. Mappings are obtained on demand and can
be purged with `MADV_DONTNEED`. `extentMutex` protects the registry; arenas and
hooks remain available through static teardown.

## Deallocation and failures

Supported frees/deletes become `*_maybe` calls. `arenaDeallocate` looks up the
pointer's extent and uses `dallocx` for selected objects. Ordinary pointers use
their original `free` or scalar/array, sized/aligned `delete`. Ownership lookup
does not validate invalid pointers or double frees.

Binding failures never fall back to ordinary DRAM. `malloc`/`calloc` return NULL
with errno; throwing `new` honors `new_handler` and `bad_alloc`; nothrow `new`
returns NULL. Failures include the site and cause in `arbiter-allocation-failure`.

The seed policy selects heap allocations. The separate
[mmap rewrite](../compiler/llvm/lib/RewriteMMapAllocations.cpp) supports private
anonymous, non-fixed mappings and forwards partial `munmap` calls to the kernel.

## Reporting

`ARBITER_ARENA_REPORT=1` enables exit-time reporting with stats-enabled jemalloc.
`allocated_bytes` measures live usable sizes; `assigned_bytes` measures mapped
extents; `resident_bytes` measures resident pages in selected heaps. Whole-process
RSS is measured separately. Page placement uses `mincore` and `move_pages`, with
zero pages and query errors reported separately.
