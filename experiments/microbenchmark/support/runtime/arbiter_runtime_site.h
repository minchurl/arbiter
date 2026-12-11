#ifndef ARBITER_RUNTIME_SITE_H
#define ARBITER_RUNTIME_SITE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Opt-in heap placement plan, configured before this site's first allocation.
// mmap placement is unchanged. Repeated/late configuration returns EBUSY.
// Default target_percent: 0 (local), 50 (interleave), 100 (target first).
// With ARBITER_PLACEMENT_STRIPE_PAGES=16..4096, accept 0..100 and bind
// a weighted portion of each window before first touch (no migration).
// max_target_bytes caps page-rounded backing mappings, including allocator
// metadata, for this site over its lifetime. UINT64_MAX means unlimited.
// Exhausting the cap deliberately places further backing in local_node;
// allocation/binding errors still fail strictly. Returns -1 with errno on error.
// If local_node equals ARBITER_TARGET_NODE, placement stays on that node and
// consumes no target budget. Plans do not migrate existing pages or adapt online.
int arbiter_set_site_placement(uint32_t site_id, int local_node,
                               unsigned target_percent,
                               uint64_t max_target_bytes);

void *arbiter_alloc_site(uint64_t size, uint64_t align, uint32_t site_id,
                         uint32_t reserved);
void *arbiter_new_site(uint64_t size, uint64_t align, uint32_t site_id,
                       uint32_t reserved);
void *arbiter_new_nothrow_site(uint64_t size, uint64_t align, uint32_t site_id,
                               uint32_t reserved);
void *arbiter_calloc_site(uint64_t count, uint64_t elem_size, uint64_t align,
                          uint32_t site_id, uint32_t reserved);
void *arbiter_mmap_site(uint64_t size, int prot, int mmap_flags,
                        uint32_t site_id, uint32_t reserved);
void arbiter_free_maybe(void *ptr);
void arbiter_cxx_delete_maybe(void *ptr);
void arbiter_cxx_delete_sized_maybe(void *ptr, uint64_t size);
void arbiter_cxx_delete_aligned_maybe(void *ptr, uint64_t align);
void arbiter_cxx_delete_sized_aligned_maybe(void *ptr, uint64_t size,
                                            uint64_t align);
void arbiter_cxx_delete_array_maybe(void *ptr);
void arbiter_cxx_delete_array_sized_maybe(void *ptr, uint64_t size);
void arbiter_cxx_delete_array_aligned_maybe(void *ptr, uint64_t align);
void arbiter_cxx_delete_array_sized_aligned_maybe(void *ptr, uint64_t size,
                                                  uint64_t align);
int arbiter_munmap_maybe(void *ptr, uint64_t size);

#ifdef __cplusplus
}
#endif

#endif // ARBITER_RUNTIME_SITE_H
