// coherence_noise.cpp
//
// Microbenchmark reproducing XIndex-H's CHA IRQ congestion pattern.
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

#include "experiment.h"
#include <atomic>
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

struct alignas(64) SpinFlag { volatile bool v; };
static SpinFlag g_noise_flag{true};

// ---- data structure ----
// 32 bytes per entry → 2 entries per 64B cache line → false sharing.
// Adjacent entries share a cache line, so CAS on entry N invalidates
// the line for any core accessing entry N±1.
struct Entry {
    uint64_t          key;
    volatile uint64_t value;
    volatile uint64_t status;  // lock + version (like XIndex-H AtomicVal::status)
    uint64_t          pad;     // fill to exactly 32 bytes
};
static_assert(sizeof(Entry) == 32, "Entry must be 32 bytes");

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
    g_table = new (micro_new_site(g_table_size * sizeof(Entry), 4)) Entry[g_table_size]();

    Xorshift64 rng(0xDEADBEEFULL);
    for (size_t i = 0; i < g_table_size; ++i) {
        g_table[i].key    = rng.next();
        g_table[i].value  = rng.next();
        g_table[i].status = 0;
        g_table[i].pad    = 0;
    }

    // Allocate ballast region and touch every page to ensure RSS.
    if (cfg.ballast_mb > 0) {
        g_ballast_elems = (cfg.ballast_mb << 20) / sizeof(uint64_t);
        g_ballast = new (micro_new_site(g_ballast_elems * sizeof(uint64_t), 5)) uint64_t[g_ballast_elems];
        for (size_t i = 0; i < g_ballast_elems; ++i) {
            g_ballast[i] = rng.next();
        }
    }
}

static void free_table() {
    micro_delete_array(g_table);
    g_table = nullptr;
    micro_delete_array(g_ballast);
    g_ballast = nullptr;
}

// ---- victim thread ----
// Each op: pick random entry → read (version-checked) or write (CAS-locked).
// Both paths touch the status field, which shares a cache line with the
// adjacent entry → HITM on every cross-core access.

struct VictimResult {
    uint64_t ops      = 0;
    uint64_t checksum = 0;
};

static void victim_thread(int id, Config cfg, VictimResult* out) {
    Xorshift64 rng(0xCAFEBABEULL ^ ((uint64_t)id * 0x9E3779B97F4A7C15ULL));
    const uint32_t read_thresh = (uint32_t)(((uint64_t)cfg.read_pct << 32) / 100);

    g_ready.fetch_add(1, std::memory_order_acq_rel);
    while (!g_start.load(std::memory_order_acquire)) { }

    uint64_t ops = 0;
    uint64_t checksum = 0;

    while (!g_stop.load(std::memory_order_relaxed)) {
        for (int k = 0; k < 64; ++k) {
            // Pick a random entry.
            size_t idx = rng.next() % g_table_size;
            Entry* e = &g_table[idx];

            // Read or write, matching XIndex-H's AtomicVal protocol:
            uint32_t coin = (uint32_t)(rng.next() >> 32);
            if (coin < read_thresh) {
                // get: version-checked read
                uint64_t v1 = e->status;
                checksum += e->value;
                uint64_t v2 = e->status;
                if (v1 != v2) checksum ^= v2;
            } else {
                // put: CAS lock → write → version++ → unlock
                uint64_t old_status;
                do {
                    old_status = e->status;
                } while (!__sync_bool_compare_and_swap(&e->status,
                         old_status, old_status | (1ULL << 60)));
                e->value = rng.next();
                e->status = (old_status + 1) & ~(1ULL << 60);
            }

            // Random read from ballast region — generates DRAM cache misses
            // between contention ops, simulating XIndex-H's large working set.
            if (g_ballast_elems > 0) {
                size_t bidx = rng.next() % g_ballast_elems;
                checksum += g_ballast[bidx];
            }

            // rcu_progress: per-op epoch increment (matches XIndex-H)
            g_epochs[id].epoch.fetch_add(1, std::memory_order_relaxed);
        }
        ops += 64;
    }

    out->ops      = ops;
    out->checksum = checksum;
}

// ---- noise threads ----

static void noise_spin_thread() {
    g_ready.fetch_add(1, std::memory_order_acq_rel);
    while (!g_start.load(std::memory_order_acquire)) { }
    while (g_noise_flag.v) { }
}

// Maintenance: full table scan + rcu_barrier + sleep(1).
static void noise_maint_thread(Config cfg) {
    g_ready.fetch_add(1, std::memory_order_acq_rel);
    while (!g_start.load(std::memory_order_acquire)) { }

    while (!g_stop.load(std::memory_order_relaxed)) {
        // Phase 1: full scan — read every entry's value.
        volatile uint64_t acc = 0;
        for (size_t i = 0; i < g_table_size; ++i) {
            acc += g_table[i].value;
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
        "  --read-pct N    read percentage (default 50)\n",
        prog);
}

int main(int argc, char** argv) {
    Config cfg;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next_arg = [&]() -> const char* {
            if (i + 1 >= argc) { usage(argv[0]); std::exit(1); }
            return argv[++i];
        };
        if      (a == "--victims")    cfg.n_victims    = std::atoi(next_arg());
        else if (a == "--noise")      cfg.n_noise      = std::atoi(next_arg());
        else if (a == "--duration")   cfg.duration_sec  = std::atoi(next_arg());
        else if (a == "--table-size") cfg.table_size    = std::strtoull(next_arg(), nullptr, 10);
        else if (a == "--ballast-mb") cfg.ballast_mb    = std::strtoull(next_arg(), nullptr, 10);
        else if (a == "--read-pct")   cfg.read_pct      = std::atoi(next_arg());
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

    if (cfg.n_victims > MAX_VICTIMS) {
        fprintf(stderr, "error: max %d victims\n", MAX_VICTIMS);
        return 1;
    }
    if (cfg.mode == NoiseMode::NONE) cfg.n_noise = 0;

    init_table(cfg);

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

    auto t0 = std::chrono::steady_clock::now();
    g_start.store(true, std::memory_order_release);
    std::this_thread::sleep_for(std::chrono::seconds(cfg.duration_sec));
    g_stop.store(true, std::memory_order_release);
    g_noise_flag.v = false;
    auto t1 = std::chrono::steady_clock::now();

    for (auto& t : victims) t.join();
    for (auto& t : noises)  t.join();

    const double secs = std::chrono::duration<double>(t1 - t0).count();
    uint64_t total_ops = 0, checksum = 0;
    for (const auto& r : results) {
        total_ops += r.ops;
        checksum  ^= r.checksum;
    }
    const double mops_total = (double)total_ops / secs / 1e6;
    const double mops_per   = mops_total / cfg.n_victims;

    printf("result: total_ops=%llu elapsed=%.3fs "
           "throughput=%.2f Mops/s per_victim=%.2f Mops/s checksum=0x%llx\n",
           (unsigned long long)total_ops, secs,
           mops_total, mops_per,
           (unsigned long long)checksum);

    free_table();
    return 0;
}
