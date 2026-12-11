#include "allocation.h"
#include "arbiter_runtime_site.h"
#include "placement.h"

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

void* micro_new_site(size_t bytes, uint32_t site) {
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

void micro_delete_array(void* pointer) {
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
