#pragma once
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

void configure_placement(const PlacementConfig& cfg);
void verify_placement(const char* phase, const char* name, void* pointer,
                      size_t bytes, int local_node, int cxl_node);
