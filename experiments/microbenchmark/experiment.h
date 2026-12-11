#ifndef MICROBENCHMARK_EXPERIMENT_H
#define MICROBENCHMARK_EXPERIMENT_H

// Experiment controls and measurements only. Allocation lives in Arbiter.
#include "arbiter_runtime_site.h"

#include <cstddef>
#include <cstdint>

// Experiment controls. These never enter the timed worker loop.
struct PlacementConfig {
    int local_node = 0;
    int cxl_node = 2;
    int table_node = 2;
    unsigned ballast_percent = 0; // 0..100 with stripe_pages; otherwise 0/50/100
    unsigned stripe_pages = 0; // 0: historical policy; 512: weighted 2 MiB windows
    uint64_t ballast_cap = UINT64_MAX; // backing bytes, not payload RSS
    bool verify_pages = false; // separate diagnostics, not performance runs
    bool check_pages_after = false; // exact placement check after timing
};

inline void configure_placement(const PlacementConfig& cfg);
inline void verify_placement(const char* phase, const char* name, void* pointer,
                      size_t bytes, int local_node, int cxl_node);

#include <cstddef>
#include <cstdint>
#include <new>

// The only integration points in the original benchmark: allocate and free.
inline void* micro_new_site(size_t bytes, uint32_t site);
inline void micro_delete_array(void* pointer);

// Sample live benchmark objects outside the measured interval.

#include <numaif.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static inline void sample_pages(const char *label, void *first, void *middle,
                                void *last) {
  void *pages[] = {first, middle, last};
  int status[3] = {-1, -1, -1};
  const long page_size = sysconf(_SC_PAGESIZE);
  if (page_size <= 0)
    exit(EXIT_FAILURE);
  for (int i = 0; i < 3; ++i)
    pages[i] = (void *)((uintptr_t)pages[i] & ~((uintptr_t)page_size - 1));
  if (move_pages(0, 3, pages, NULL, status, 0) != 0) {
    perror("move_pages");
    exit(EXIT_FAILURE);
  }
  printf("placement object=%s nodes=%d,%d,%d\n", label, status[0], status[1],
         status[2]);
}

// Optional perf-stat FIFO control; initialization and validation stay uncounted.
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static inline void perf_window(bool enabled) {
  const char *control = getenv("ARBITER_MICRO_PERF_CONTROL");
  const char *ack = getenv("ARBITER_MICRO_PERF_ACK");
  if (!control && !ack) return;
  if (!control || !ack) {
    fprintf(stderr, "perf control requires both control and acknowledgement FIFOs\n");
    exit(EXIT_FAILURE);
  }
  // Keep the writer open between commands: EOF makes perf close its control
  // channel, so reopening it for disable would fail.
  static int ctl_fd = -1, ack_fd = -1;
  if (ctl_fd < 0) {
    ctl_fd = open(control, O_WRONLY | O_NONBLOCK);
    ack_fd = open(ack, O_RDONLY | O_NONBLOCK);
  }
  const char *command = enabled ? "enable\n" : "disable\n";
  // perf versions may include the trailing NUL in their acknowledgement.
  char reply[16];
  struct pollfd pending = {ack_fd, POLLIN, 0};
  if (ctl_fd < 0 || ack_fd < 0 ||
      write(ctl_fd, command, strlen(command)) != (ssize_t)strlen(command) ||
      poll(&pending, 1, 5000) != 1 || !(pending.revents & POLLIN) ||
      read(ack_fd, reply, sizeof(reply)) < 4 || memcmp(reply, "ack\n", 4)) {
    fprintf(stderr, "perf control handshake failed\n");
    exit(EXIT_FAILURE);
  }
  if (!enabled) {
    close(ack_fd);
    close(ctl_fd);
    ack_fd = ctl_fd = -1;
  }
}

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <numa.h>
#include <numaif.h>
#include <unistd.h>
#include <vector>

static void fail(const char* action) {
    std::perror(action);
    std::exit(2);
}

inline void configure_placement(const PlacementConfig& cfg) {
    if (numa_available() < 0 || cfg.local_node == cfg.cxl_node ||
        (cfg.table_node != cfg.local_node && cfg.table_node != cfg.cxl_node) ||
        cfg.ballast_percent > 100 ||
        (cfg.stripe_pages && (cfg.stripe_pages < 16 || cfg.stripe_pages > 4096)) ||
        (!cfg.stripe_pages && cfg.ballast_percent != 0 && cfg.ballast_percent != 50 && cfg.ballast_percent != 100)) {
        std::fprintf(stderr, "placement needs distinct nodes; percent 0/50/100 or 0..100 with stripe_pages=16..4096\n");
        std::exit(2);
    }
    for (int node : {cfg.local_node, cfg.cxl_node})
        if (node < 0 || node > numa_max_node() || !numa_bitmask_isbitset(numa_all_nodes_ptr, node)) {
            std::fprintf(stderr, "unavailable NUMA node: %d\n", node);
            std::exit(2);
        }
    char node[32];
    std::snprintf(node, sizeof(node), "%d", cfg.cxl_node);
    if (setenv("ARBITER_TARGET_NODE", node, 1)) fail("setenv");
    char stripe[32];
    std::snprintf(stripe, sizeof(stripe), "%u", cfg.stripe_pages);
    if (setenv("ARBITER_PLACEMENT_STRIPE_PAGES", stripe, 1)) fail("setenv stripe");
    // Site 4 is the table; keeping the original target policy preserves the
    // historical CXL table. Site 5 is ballast, configured before first touch.
    if (cfg.table_node == cfg.local_node &&
        arbiter_set_site_placement(4, cfg.local_node, 0, 0)) fail("table plan");
    if (arbiter_set_site_placement(5, cfg.local_node, cfg.ballast_percent, cfg.ballast_cap))
        fail("ballast plan");
    std::printf("experiment: local_node=%d cxl_node=%d table_node=%d ballast_cxl_percent=%u cap_bytes=%llu verify_pages=%d stripe_pages=%u\n",
                cfg.local_node, cfg.cxl_node, cfg.table_node, cfg.ballast_percent,
                static_cast<unsigned long long>(cfg.ballast_cap), cfg.verify_pages, cfg.stripe_pages);
}

inline void verify_placement(const char* phase, const char* name, void* pointer,
                      size_t bytes, int local_node, int cxl_node) {
    if (!bytes) return;
    const long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) fail("page size");
    const uintptr_t first = reinterpret_cast<uintptr_t>(pointer) & ~(uintptr_t(page_size) - 1);
    const uintptr_t end = reinterpret_cast<uintptr_t>(pointer) + bytes;
    const size_t total = (end - first + page_size - 1) / page_size;
    std::map<int, size_t> counts;
    uint64_t hash = 14695981039346656037ULL;
    std::vector<void*> pages(4096);
    std::vector<int> status(4096);
    for (size_t offset = 0; offset < total; offset += pages.size()) {
        const size_t count = std::min(pages.size(), total - offset);
        for (size_t j = 0; j < count; ++j) pages[j] = reinterpret_cast<void*>(first + (offset + j) * page_size);
        // nodes=nullptr queries placement; it never migrates pages.
        if (move_pages(0, count, pages.data(), nullptr, status.data(), 0)) fail("query pages");
        for (size_t j = 0; j < count; ++j) {
            if (status[j] < 0) { errno = -status[j]; fail("page status"); }
            if (status[j] != local_node && status[j] != cxl_node) {
                std::fprintf(stderr, "unexpected page node: %d\n", status[j]); std::exit(2);
            }
            ++counts[status[j]];
            hash = (hash ^ static_cast<uint64_t>(status[j])) * 1099511628211ULL;
        }
    }
    std::printf("pages: phase=%s object=%s bytes=%zu pages=%zu page_size=%ld local_pages=%zu cxl_pages=%zu order_hash=%016llx\n",
                phase, name, bytes, total, page_size, counts[local_node], counts[cxl_node],
                static_cast<unsigned long long>(hash));
}

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>

namespace {
struct Allocation { void* pointer = nullptr; size_t bytes = 0; uint32_t site = 0; };
Allocation allocations[2];
PlacementConfig placement;
bool initialized = false;

int option(const char* name, int fallback) {
    const char* raw = std::getenv(name);
    if (!raw) return fallback;
    char* end = nullptr;
    errno = 0;
    const long value = std::strtol(raw, &end, 10);
    if (!*raw || errno || *end || value < 0 || value > INT_MAX) {
        std::fprintf(stderr, "invalid allocation setting: %s=%s\n", name, raw);
        std::exit(2);
    }
    return static_cast<int>(value);
}

void initialize() {
    if (initialized) return;
    // Called by the first allocation in main, before any worker is created.
    placement.local_node = option("MICRO_LOCAL_NODE", 0);
    placement.cxl_node = option("MICRO_CXL_NODE", 2);
    placement.table_node = option("MICRO_TABLE_NODE", 2);
    placement.ballast_percent = option("MICRO_BALLAST_CXL_PERCENT", 0);
    placement.stripe_pages = option("MICRO_PLACEMENT_STRIPE_PAGES", 0);
    const int check = option("MICRO_CHECK_PAGES_AFTER", 1);
    if (check > 1) { std::fprintf(stderr, "MICRO_CHECK_PAGES_AFTER must be 0 or 1\n"); std::exit(2); }
    placement.check_pages_after = check;
    configure_placement(placement);
    initialized = true;
}
} // namespace

inline void* micro_new_site(size_t bytes, uint32_t site) {
    initialize();
    if (site != 4 && site != 5) { std::fprintf(stderr, "unexpected allocation site\n"); std::exit(2); }
    Allocation& record = allocations[site - 4];
    if (record.pointer) { std::fprintf(stderr, "duplicate live allocation site\n"); std::exit(2); }
    // Match ordinary new's required alignment. The backend may align further.
    void* pointer = arbiter_new_site(bytes, __STDCPP_DEFAULT_NEW_ALIGNMENT__, site, 0);
    record = {pointer, bytes, site};
    std::printf("allocation: object=%s site=%u bytes=%zu pointer=%p alignment=%u\n",
                site == 4 ? "table" : "ballast", site, bytes, pointer,
                unsigned(__STDCPP_DEFAULT_NEW_ALIGNMENT__));
    return pointer;
}

inline void micro_delete_array(void* pointer) {
    if (!pointer) return;
    for (auto& record : allocations) {
        if (record.pointer != pointer) continue;
        // Original main calls delete only after timing and joining all threads.
        if (placement.check_pages_after)
            verify_placement("after", record.site == 4 ? "table" : "ballast", pointer,
                             record.bytes, placement.local_node, placement.cxl_node);
        arbiter_cxx_delete_array_maybe(pointer);
        record.pointer = nullptr;
        return;
    }
    std::fprintf(stderr, "free of untracked allocation\n");
    std::exit(2);
}

#endif // MICROBENCHMARK_EXPERIMENT_H
