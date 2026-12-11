#include "placement.h"
#include "arbiter_runtime_site.h"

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

void configure_placement(const PlacementConfig& cfg) {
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

void verify_placement(const char* phase, const char* name, void* pointer,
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
