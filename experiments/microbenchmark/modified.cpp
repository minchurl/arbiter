// coherence_noise.cpp
//
// Synthetic coherence, memory-traffic and maintenance microbenchmark.
// The shared-table and epoch protocol is inspired by XIndex-H.
//
// Core mechanism: many threads doing CAS-locked writes on 32-byte entries
// (2 per cache line → false sharing + HITM). Maintenance noise threads
// scan the same table, creating additional coherence traffic.
//
// Noise modes:
//   none     - baseline (victims only)
//   spin     - naked while(flag); (XIndex-H master thread)
//   maint    - periodic full table scan + rcu_barrier + sleep(1)
//   combined - spin master + maint workers simultaneously

#include "page-sample.h"
#include "perf-window.h"
#include "placement.h"
#include "arbiter_runtime_site.h"
#include <new>
#include <atomic>
#include <cerrno>
#include <limits>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

static constexpr int MAX_VICTIMS = 256;
#ifndef ARBITER_MICRO_ENTRY_BYTES
#define ARBITER_MICRO_ENTRY_BYTES 32
#endif
#ifndef ARBITER_MICRO_EPOCH_STORE
#define ARBITER_MICRO_EPOCH_STORE 1
#endif
static_assert(ARBITER_MICRO_ENTRY_BYTES == 32 || ARBITER_MICRO_ENTRY_BYTES == 64,
              "entry size must be 32 or 64");
static constexpr uint64_t LOCK_BIT = 1ULL << 60;
static inline void spin_pause() {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
}

enum class NoiseMode { NONE, SPIN, MAINT, COMBINED };

struct Config {
    int       n_victims    = 16;
    int       n_noise      = 2;
    int       duration_sec = 10;
    size_t    table_size   = 1000000;  // total entries
    size_t    ballast_mb   = 0;        // large region for random reads (MB)
    int       read_pct     = 50;
    NoiseMode mode         = NoiseMode::NONE;
};

// ---- fast PRNG ----
struct Xorshift64 {
    uint64_t s;
    explicit Xorshift64(uint64_t seed) : s(seed ? seed : 1) {}
    uint64_t next() {
        uint64_t x = s;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        return s = x;
    }
};

// ---- shared control ----
alignas(64) static std::atomic<bool> g_start{false};
alignas(64) static std::atomic<bool> g_stop{false};
alignas(64) static std::atomic<int>  g_ready{0};

struct alignas(64) SpinFlag { std::atomic<bool> v; };
static SpinFlag g_noise_flag{true};

// ---- data structure ----
// Default: 32 bytes per entry, two entries per cache line. The 64-byte
// comparison removes adjacent-entry false sharing but retains true sharing.
// Adjacent entries share a cache line, so CAS on entry N invalidates
// the line for any core accessing entry N±1.
struct Entry {
    uint64_t          key;
    uint64_t          value;
    uint64_t          status;  // lock + version (like XIndex-H AtomicVal::status)
    uint64_t          pad[ARBITER_MICRO_ENTRY_BYTES / 8 - 3];
};
static_assert(sizeof(Entry) == ARBITER_MICRO_ENTRY_BYTES, "unexpected entry size");

static Entry*  g_table      = nullptr;
static size_t  g_table_size = 0;

// Large ballast region for random reads — inflates RSS and generates
// DRAM traffic (cache misses) between contention ops on the small table.
static uint64_t* g_ballast      = nullptr;
static size_t    g_ballast_elems = 0;  // number of uint64_t elements

// ---- per-victim epoch for rcu_barrier ----
struct alignas(64) EpochCounter {
    std::atomic<uint64_t> epoch{0};
};
static EpochCounter g_epochs[MAX_VICTIMS];

// ---- helpers ----
static const char* mode_name(NoiseMode m) {
    switch (m) {
        case NoiseMode::NONE:     return "none";
        case NoiseMode::SPIN:     return "spin";
        case NoiseMode::MAINT:    return "maint";
        case NoiseMode::COMBINED: return "combined";
    }
    return "?";
}

// ---- initialization ----
static void init_table(const Config& cfg) {
    g_table_size = cfg.table_size;
    // Explicit equivalents of the historical LLVM allocation rewrite.
    // The timed worker is the corrected version used in the earlier experiment.
    void* table_storage = arbiter_new_site(g_table_size * sizeof(Entry), 64, 4, 0);
    g_table = new (table_storage) Entry[g_table_size]();

    Xorshift64 rng(0xDEADBEEFULL);
    for (size_t i = 0; i < g_table_size; ++i) {
        g_table[i].key    = rng.next();
        g_table[i].value  = rng.next();
        g_table[i].status = 0;
        for (auto& pad : g_table[i].pad) pad = 0;
    }

    // Allocate ballast region and touch every page to ensure RSS.
    if (cfg.ballast_mb > 0) {
        g_ballast_elems = (cfg.ballast_mb << 20) / sizeof(uint64_t);
        void* ballast_storage = arbiter_new_site(g_ballast_elems * sizeof(uint64_t), 64, 5, 0);
        g_ballast = new (ballast_storage) uint64_t[g_ballast_elems];
        for (size_t i = 0; i < g_ballast_elems; ++i) {
            g_ballast[i] = rng.next();
        }
    }
}

static void free_table() {
    arbiter_cxx_delete_array_maybe(g_table);
    g_table = nullptr;
    arbiter_cxx_delete_array_maybe(g_ballast);
    g_ballast = nullptr;
}

// ---- victim thread ----
// Each op: pick random entry → read (version-checked) or write (CAS-locked).
// Both paths touch status; 32-byte entries also share lines with neighbors.
// Ownership transfers depend on access interleaving and cache residency.

struct VictimResult {
    uint64_t ops      = 0;
    uint64_t checksum = 0;
    uint64_t writes   = 0;
};

static void victim_thread(int id, Config cfg, VictimResult* out) {
    Xorshift64 rng(0xCAFEBABEULL ^ ((uint64_t)id * 0x9E3779B97F4A7C15ULL));
    const uint64_t read_thresh = ((uint64_t)cfg.read_pct << 32) / 100;

    g_ready.fetch_add(1, std::memory_order_acq_rel);
    while (!g_start.load(std::memory_order_acquire)) { }

    uint64_t ops = 0;
    uint64_t checksum = 0;
    uint64_t writes = 0;

    while (!g_stop.load(std::memory_order_relaxed)) {
        for (int k = 0; k < 64; ++k) {
            // Pick a random entry.
            size_t idx = rng.next() % g_table_size;
            Entry* e = &g_table[idx];

            // Read or write, matching XIndex-H's AtomicVal protocol:
            uint32_t coin = (uint32_t)(rng.next() >> 32);
            if (coin < read_thresh) {
                // Atomic version-checked read; retry while a writer owns the entry.
                uint64_t before, value;
                do {
                    do {
                        before = __atomic_load_n(&e->status, __ATOMIC_ACQUIRE);
                        if (before & LOCK_BIT) spin_pause();
                    } while (before & LOCK_BIT);
                    // Seeing a new value also orders its writer's lock before
                    // the status recheck (including in the C++ memory model).
                    value = __atomic_load_n(&e->value, __ATOMIC_ACQUIRE);
                } while (before != __atomic_load_n(&e->status, __ATOMIC_RELAXED));
                checksum += value;
            } else {
                // Only an unlocked status may be acquired. CAS(locked, locked)
                // would succeed without acquiring exclusive ownership.
                uint64_t old_status;
                do {
                    do {
                        old_status = __atomic_load_n(&e->status, __ATOMIC_RELAXED);
                        if (old_status & LOCK_BIT) spin_pause();
                    } while (old_status & LOCK_BIT);
                } while (!__atomic_compare_exchange_n(&e->status, &old_status,
                         old_status | LOCK_BIT, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED));
                __atomic_store_n(&e->value, rng.next(), __ATOMIC_RELEASE);
                __atomic_store_n(&e->status, old_status + 1, __ATOMIC_RELEASE);
                ++writes;
            }

            // Random read from ballast region — generates DRAM cache misses
            // between contention ops, simulating XIndex-H's large working set.
            if (g_ballast_elems > 0) {
                size_t bidx = rng.next() % g_ballast_elems;
                checksum += g_ballast[bidx];
            }

            // rcu_progress: per-op epoch increment (matches XIndex-H)
#if ARBITER_MICRO_EPOCH_STORE
            // This victim is the only writer of its counter. Publish the same
            // per-operation progress without an unnecessary locked RMW.
            g_epochs[id].epoch.store(ops + k + 1, std::memory_order_relaxed);
#else
            g_epochs[id].epoch.fetch_add(1, std::memory_order_relaxed);
#endif
        }
        ops += 64;
    }

    out->ops      = ops;
    out->checksum = checksum;
    out->writes   = writes;
}

// ---- noise threads ----

static void noise_spin_thread() {
    g_ready.fetch_add(1, std::memory_order_acq_rel);
    while (!g_start.load(std::memory_order_acquire)) { }
    while (g_noise_flag.v.load(std::memory_order_relaxed)) { }
}

// Maintenance: full table scan + rcu_barrier + sleep(1).
static void noise_maint_thread(Config cfg) {
    g_ready.fetch_add(1, std::memory_order_acq_rel);
    while (!g_start.load(std::memory_order_acquire)) { }

    while (!g_stop.load(std::memory_order_relaxed)) {
        // Phase 1: full scan — read every entry's value.
        volatile uint64_t acc = 0;
        for (size_t i = 0; i < g_table_size; ++i) {
            acc += __atomic_load_n(&g_table[i].value, __ATOMIC_RELAXED);
        }

        // Phase 2: rcu_barrier — spin-wait for every victim to advance.
        uint64_t saved[MAX_VICTIMS];
        for (int v = 0; v < cfg.n_victims; ++v) {
            saved[v] = g_epochs[v].epoch.load(std::memory_order_acquire);
        }
        for (int v = 0; v < cfg.n_victims; ++v) {
            while (g_epochs[v].epoch.load(std::memory_order_acquire) <= saved[v]) {
                if (g_stop.load(std::memory_order_relaxed)) return;
            }
        }

        // Phase 3: sleep between maintenance rounds.
        sleep(1);
    }
}

// ---- cli ----
static void usage(const char* prog) {
    fprintf(stderr,
        "usage: %s [options]\n"
        "  --victims N     victim worker threads (default 16)\n"
        "  --noise N       noise threads (default 2)\n"
        "  --mode MODE     none | spin | maint | combined (default none)\n"
        "  --duration SEC  measurement window (default 10)\n"
        "  --table-size N  total entries (default 1000000)\n"
        "  --ballast-mb N  large region for random reads in MB (default 0)\n"
        "  --read-pct N    read percentage (default 50)\n"
        "  --local-node N / --cxl-node N / --table-node N (defaults 0/2/2)\n"
        "  --ballast-cxl-percent N   0..100 with stripes; otherwise 0 | 50 | 100\n"
        "  --stripe-pages N         0: page interleave (default); 16..4096: weighted windows\n"
        "  --ballast-cxl-cap-mib N   optional CXL backing budget in MiB\n"
        "  --verify-pages          full before/after page query; diagnostic only\n"
        "  --check-pages-after     full page query after the measurement window\n",
        prog);
}

static size_t parse_number(const char* value) {
    char* end = nullptr;
    errno = 0;
    unsigned long long n = std::strtoull(value, &end, 10);
    if (!*value || *value == '-' || errno || *end || n > std::numeric_limits<size_t>::max()) {
        fprintf(stderr, "invalid non-negative integer: %s\n", value);
        std::exit(1);
    }
    return static_cast<size_t>(n);
}
static int parse_int(const char* value) {
    size_t n = parse_number(value);
    if (n > std::numeric_limits<int>::max()) std::exit(1);
    return static_cast<int>(n);
}

int main(int argc, char** argv) {
    Config cfg;
    PlacementConfig placement;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next_arg = [&]() -> const char* {
            if (i + 1 >= argc) { usage(argv[0]); std::exit(1); }
            return argv[++i];
        };
        if      (a == "--victims")    cfg.n_victims    = parse_int(next_arg());
        else if (a == "--noise")      cfg.n_noise      = parse_int(next_arg());
        else if (a == "--duration")   cfg.duration_sec  = parse_int(next_arg());
        else if (a == "--table-size") cfg.table_size    = parse_number(next_arg());
        else if (a == "--ballast-mb") cfg.ballast_mb    = parse_number(next_arg());
        else if (a == "--read-pct")   cfg.read_pct      = parse_int(next_arg());
        else if (a == "--local-node") placement.local_node = parse_int(next_arg());
        else if (a == "--cxl-node") placement.cxl_node = parse_int(next_arg());
        else if (a == "--table-node") placement.table_node = parse_int(next_arg());
        else if (a == "--ballast-cxl-percent") placement.ballast_percent = parse_int(next_arg());
        else if (a == "--stripe-pages") placement.stripe_pages = parse_int(next_arg());
        else if (a == "--ballast-cxl-cap-mib") {
            size_t mib = parse_number(next_arg());
            if (mib > (UINT64_MAX >> 20)) return 1;
            placement.ballast_cap = uint64_t(mib) << 20;
        }
        else if (a == "--verify-pages") placement.verify_pages = true;
        else if (a == "--check-pages-after") placement.check_pages_after = true;
        else if (a == "--mode") {
            std::string m = next_arg();
            if      (m == "none")     cfg.mode = NoiseMode::NONE;
            else if (m == "spin")     cfg.mode = NoiseMode::SPIN;
            else if (m == "maint")    cfg.mode = NoiseMode::MAINT;
            else if (m == "combined") cfg.mode = NoiseMode::COMBINED;
            else { usage(argv[0]); return 1; }
        }
        else if (a == "-h" || a == "--help") { usage(argv[0]); return 0; }
        else { usage(argv[0]); return 1; }
    }

    if (cfg.n_victims < 1 || cfg.n_noise > MAX_VICTIMS || cfg.duration_sec < 1 ||
        !cfg.table_size || cfg.read_pct > 100 ||
        cfg.table_size > std::numeric_limits<size_t>::max() / sizeof(Entry) ||
        cfg.ballast_mb > (std::numeric_limits<size_t>::max() >> 20)) {
        fprintf(stderr, "invalid configuration: positive victims/duration/table required; read-pct 0..100\n");
        return 1;
    }
    if (cfg.n_victims > MAX_VICTIMS) {
        fprintf(stderr, "error: max %d victims\n", MAX_VICTIMS);
        return 1;
    }
    if (cfg.mode == NoiseMode::NONE) cfg.n_noise = 0;

    configure_placement(placement);
    init_table(cfg);
    if (placement.verify_pages) {
        verify_placement("before", "table", g_table, g_table_size * sizeof(Entry), placement.local_node, placement.cxl_node);
        verify_placement("before", "ballast", g_ballast, g_ballast_elems * sizeof(uint64_t), placement.local_node, placement.cxl_node);
    }
    printf("objects: table=%p table_bytes=%zu ballast=%p ballast_bytes=%zu epochs=%p epochs_bytes=%zu\n",
           (void*)g_table, g_table_size * sizeof(Entry), (void*)g_ballast,
           g_ballast_elems * sizeof(uint64_t), (void*)g_epochs, sizeof(g_epochs));

    size_t table_mb = (g_table_size * sizeof(Entry)) >> 20;

    int n_maint = 0, n_spin = 0;
    switch (cfg.mode) {
        case NoiseMode::NONE:     break;
        case NoiseMode::SPIN:     n_spin = cfg.n_noise; break;
        case NoiseMode::MAINT:    n_maint = cfg.n_noise; break;
        case NoiseMode::COMBINED: n_maint = cfg.n_noise; n_spin = 1; break;
    }
    int total_noise = n_maint + n_spin;

    printf("config: victims=%d noise=%d(maint=%d,spin=%d) mode=%s duration=%ds\n"
           "  table_size=%zu entries (%zuMB) ballast=%zuMB read_pct=%d\n",
           cfg.n_victims, total_noise, n_maint, n_spin,
           mode_name(cfg.mode), cfg.duration_sec,
           g_table_size, table_mb, cfg.ballast_mb, cfg.read_pct);

    printf("layout: entry_bytes=%zu epoch_store=%d table_alignment=%zu\n",
           sizeof(Entry), ARBITER_MICRO_EPOCH_STORE, (uintptr_t)g_table % 64);
    if (ARBITER_MICRO_ENTRY_BYTES == 64 && (uintptr_t)g_table % 64) {
        fprintf(stderr, "64-byte entry experiment requires a cache-line-aligned table\n");
        return 2;
    }

    std::vector<VictimResult> results(cfg.n_victims);
    std::vector<std::thread>  victims, noises;

    for (int i = 0; i < cfg.n_victims; ++i) {
        victims.emplace_back(victim_thread, i, cfg, &results[i]);
    }
    for (int i = 0; i < n_spin; ++i) {
        noises.emplace_back(noise_spin_thread);
    }
    for (int i = 0; i < n_maint; ++i) {
        noises.emplace_back(noise_maint_thread, cfg);
    }

    const int total_threads = cfg.n_victims + total_noise;
    while (g_ready.load(std::memory_order_acquire) < total_threads) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    perf_window(true);
    auto t0 = std::chrono::steady_clock::now();
    g_start.store(true, std::memory_order_release);
    std::this_thread::sleep_for(std::chrono::seconds(cfg.duration_sec));
    g_stop.store(true, std::memory_order_release);
    g_noise_flag.v = false;
    auto t1 = std::chrono::steady_clock::now();
    perf_window(false);

    for (auto& t : victims) t.join();
    for (auto& t : noises)  t.join();

    const double secs = std::chrono::duration<double>(t1 - t0).count();
    uint64_t total_ops = 0, checksum = 0, total_writes = 0;
    for (const auto& r : results) {
        total_ops += r.ops;
        total_writes += r.writes;
        checksum  ^= r.checksum;
    }
    const double mops_total = (double)total_ops / secs / 1e6;
    const double mops_per   = mops_total / cfg.n_victims;

    printf("result: total_ops=%llu elapsed=%.6fs "
           "throughput=%.2f Mops/s per_victim=%.2f Mops/s checksum=0x%llx\n",
           (unsigned long long)total_ops, secs,
           mops_total, mops_per,
           (unsigned long long)checksum);

    uint64_t versions = 0;
    for (size_t i = 0; i < g_table_size; ++i) {
        if (g_table[i].status & LOCK_BIT) return 2;
        versions += g_table[i].status;
    }
    if (versions != total_writes) {
        fprintf(stderr, "lost writes: versions=%llu writes=%llu\n",
                (unsigned long long)versions, (unsigned long long)total_writes);
        return 2;
    }
    for (int i = 0; i < cfg.n_victims; ++i)
        if (g_epochs[i].epoch.load() != results[i].ops) return 2;
    printf("validation: reads=%llu writes=%llu versions=%llu status=ok\n",
           (unsigned long long)(total_ops - total_writes),
           (unsigned long long)total_writes, (unsigned long long)versions);
    sample_pages("table", g_table, &g_table[g_table_size / 2], &g_table[g_table_size - 1]);
    if (g_ballast_elems)
        sample_pages("ballast", g_ballast, &g_ballast[g_ballast_elems / 2],
                     &g_ballast[g_ballast_elems - 1]);
    if (placement.verify_pages || placement.check_pages_after) {
        verify_placement("after", "table", g_table, g_table_size * sizeof(Entry), placement.local_node, placement.cxl_node);
        verify_placement("after", "ballast", g_ballast, g_ballast_elems * sizeof(uint64_t), placement.local_node, placement.cxl_node);
    }
    free_table();
    return 0;
}
