#ifndef MICROBENCHMARK_SUPPORT_H
#define MICROBENCHMARK_SUPPORT_H

// Shared implementation only; the four benchmark programs are separate .cpp files.
// Declarations and optional measurement helpers are visible to the workloads.
// build.py compiles the four implementation sections as separate translation
// units with their original optimization flags. Placement behavior is unchanged.

// ---- runtime/arbiter_runtime_site.h ----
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

// ---- runtime/arbiter_jemalloc_arena.h ----
#ifndef ARBITER_JEMALLOC_ARENA_H
#define ARBITER_JEMALLOC_ARENA_H

#include <cstdint>

namespace arbiter::runtime {

struct AllocationError {
  const char *stage;
  int code;
};
AllocationError arenaError();

void *arenaAllocate(uint64_t size, uint64_t align, uint32_t siteId);
// Returns false for ordinary pointers, whose original free/delete must run.
bool arenaDeallocate(void *ptr);
void *arenaMap(uint64_t size, int prot, int flags);

} // namespace arbiter::runtime

#endif // ARBITER_JEMALLOC_ARENA_H

// ---- placement.h ----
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

// ---- allocation.h ----
#include <cstddef>
#include <cstdint>
#include <new>

// The only integration points in the original benchmark: allocate and free.
void* micro_new_site(size_t bytes, uint32_t site);
void micro_delete_array(void* pointer);

// ---- page-sample.h ----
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

// ---- perf-window.h ----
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

#ifdef CXL_ARENA_IMPLEMENTATION
// ---- runtime/arbiter_jemalloc_arena.cpp ----

#include <cerrno>
#include <sys/mman.h>

#if ARBITER_HAS_NUMA_ARENA
#include <jemalloc/jemalloc.h>
#include <numa.h>
#include <numaif.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <new>
#include <vector>

namespace arbiter::runtime {
namespace {
constexpr uint32_t kMaxSiteId = 65535;
thread_local AllocationError lastError{nullptr, 0};

void *fail(const char *stage, int code) {
  lastError = {stage, code};
  errno = code;
  return nullptr;
}

struct Placement {
  unsigned percent;
  uint64_t limit;
  int localNode;
  bitmask *local, *interleaved;
};
struct Arena;
struct Site : extent_hooks_t {
  Arena *owner;
  const Placement *placement = nullptr;
  std::atomic<uint64_t> targetAssigned{0};
  unsigned arena;
  uint64_t firstSize;
  std::atomic<bool> mixedSizes{false};
};
struct Extent {
  size_t size;
  unsigned arena;
};

// Only backing mappings are tracked here. jemalloc owns object allocation,
// free-space management and statistics. Mappings and hooks outlive static
// destructors; freed objects/extents are reused by jemalloc until process exit.
struct Arena : extent_hooks_t {
  int node;
  size_t pageSize, alignment, stripePages = 0;
  bitmask *mask;
  bool reportEnabled;
  std::atomic<Site *> sites[kMaxSiteId + 1]{};
  std::mutex siteMutex, extentMutex;
  std::mutex placementMutex;
  std::map<uint32_t, Placement> placements;
  std::map<uintptr_t, Extent> extents;

  static Arena *create();
  void report();
  void reportResidency(const std::map<uintptr_t, Extent> &ranges);

  bool bind(void *ptr, size_t size, unsigned flags = 0) {
    if (mbind(ptr, size, MPOL_BIND, mask->maskp, mask->size + 1, flags) == 0)
      return true;
    int error = errno;
    munmap(ptr, size);
    fail("mbind", error);
    return false;
  }

  bool bindPlanned(Site &site, void *ptr, size_t size, uint64_t &charged) {
    const Placement &plan = *site.placement;
    auto apply = [&](size_t bytes, int mode, bitmask *nodes) {
      if (!bytes || mbind(ptr, bytes, mode, nodes->maskp, nodes->size + 1, 0) == 0)
        return true;
      fail("mbind-placement-plan", errno);
      return false;
    };
    charged = 0;
    if (!apply(size, MPOL_BIND, plan.local))
      return false;
    if (!plan.percent || plan.localNode == node)
      return true;
    uint64_t used = site.targetAssigned.load(std::memory_order_relaxed);
    uint64_t available = (plan.limit - used) / pageSize;
    size_t pages = size / pageSize;
    size_t targetPages = std::min<uint64_t>(available, pages);
    if (!targetPages)
      return true;
    if (stripePages && plan.percent != 100) {
      // Every window gets its weighted share, before any user data is touched.
      // Cumulative rounding prevents rounding error from accumulating per window.
      auto quota = [&](size_t count) -> size_t {
        return (count / 100) * plan.percent + (count % 100) * plan.percent / 100;
      };
      size_t remaining = targetPages;
      for (size_t first = 0; first < pages && remaining; first += stripePages) {
        size_t last = first + std::min(stripePages, pages - first);
        size_t count = std::min(remaining, quota(last) - quota(first));
        if (!count) continue;
        void* start = static_cast<char*>(ptr) + first * pageSize;
        if (mbind(start, count * pageSize, MPOL_BIND, mask->maskp, mask->size + 1, 0)) {
          fail("mbind-weighted-stripe", errno);
          return false;
        }
        remaining -= count;
        charged += count * pageSize;
      }
      return true;
    }
    if (plan.percent == 50) {
      // An odd-length interleaved range may put its extra page on either
      // node. Charge the ceiling so the budget is always an upper bound.
      size_t spread = targetPages >= (pages + 1) / 2 ? pages : 2 * targetPages;
      charged = ((spread + 1) / 2) * pageSize;
      return apply(spread * pageSize, MPOL_INTERLEAVE, plan.interleaved);
    }
    charged = targetPages * pageSize;
    return apply(charged, MPOL_BIND, mask);
  }

  static void *mapExtent(extent_hooks_t *hooks, void *newAddr, size_t size,
                         size_t align, bool *zero, bool *commit,
                         unsigned index) {
    auto &site = *static_cast<Site *>(hooks);
    auto &arena = *site.owner;
    // Refuse fixed-address requests rather than overwriting an existing map.
    // jemalloc can retry with an unconstrained address.
    if (newAddr || size > std::numeric_limits<size_t>::max() - align)
      return nullptr;
    size_t bytes = size + (align > arena.pageSize ? align : 0);
    void *mapping = mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapping == MAP_FAILED)
      return fail("extent-mmap", errno);
    uintptr_t base = reinterpret_cast<uintptr_t>(mapping);
    uintptr_t start = (base + align - 1) & ~(align - 1);
    size_t prefix = start - base, suffix = bytes - prefix - size;
    if (prefix)
      munmap(mapping, prefix);
    if (suffix)
      munmap(reinterpret_cast<void *>(start + size), suffix);
    void *ptr = reinterpret_cast<void *>(start);
    std::unique_lock<std::mutex> placementLock(arena.placementMutex,
                                              std::defer_lock);
    uint64_t charged = 0;
    if (site.placement) {
      placementLock.lock();
      if (!arena.bindPlanned(site, ptr, size, charged)) {
        int error = errno;
        munmap(ptr, size);
        errno = error;
        return nullptr;
      }
    } else if (!arena.bind(ptr, size)) {
      return nullptr;
    }
    try {
      std::lock_guard<std::mutex> lock(arena.extentMutex);
      arena.extents.emplace(start, Extent{size, index});
    } catch (const std::bad_alloc &) {
      munmap(ptr, size);
      return fail("extent-registry", ENOMEM);
    }
    site.targetAssigned.fetch_add(charged, std::memory_order_relaxed);
    *zero = *commit = true;
    return ptr;
  }

  static bool splitExtent(extent_hooks_t *, void *, size_t, size_t, size_t,
                          bool, unsigned) {
    return false;
  }
  static bool mergeExtents(extent_hooks_t *, void *, size_t, void *, size_t,
                           bool, unsigned) {
    return false;
  }
  static bool purgeExtent(extent_hooks_t *, void *addr, size_t, size_t offset,
                          size_t length, unsigned) {
    return madvise(static_cast<char *>(addr) + offset, length, MADV_DONTNEED) !=
           0;
  }
};

std::atomic<Arena *> activeArena{nullptr};

bool powerOfTwo(uint64_t n) { return n && !(n & (n - 1)); }

Arena *Arena::create() {
  const char *backend = std::getenv("ARBITER_HEAP_BACKEND");
  const char *strict = std::getenv("ARBITER_ARENA_STRICT");
  if ((backend && std::strcmp(backend, "arena")) ||
      (strict && std::strcmp(strict, "1"))) {
    fail("config-strict-arena", EINVAL);
    return nullptr;
  }
  const char *rawNode = std::getenv("ARBITER_TARGET_NODE");
  char *end;
  errno = 0;
  long node = rawNode ? std::strtol(rawNode, &end, 10) : -1;
  if (!rawNode || errno || end == rawNode || *end || node < 0 ||
      node > std::numeric_limits<int>::max()) {
    fail("config-target-node", EINVAL);
    return nullptr;
  }
  if (numa_available() < 0 || node > numa_max_node() ||
      !numa_bitmask_isbitset(numa_all_nodes_ptr, node)) {
    fail("numa-node", ENODEV);
    return nullptr;
  }
  long page = sysconf(_SC_PAGESIZE);
  if (page <= 0) {
    fail("page-size", EINVAL);
    return nullptr;
  }
  size_t alignment = 64;
  if (const char *raw = std::getenv("ARBITER_ARENA_SLOT_ALIGNMENT")) {
    errno = 0;
    alignment = std::strtoull(raw, &end, 10);
    if (errno || end == raw || *end)
      alignment = 0;
  }
  if (!powerOfTwo(alignment) || alignment < alignof(std::max_align_t) ||
      alignment > static_cast<size_t>(page)) {
    fail("config-alignment", EINVAL);
    return nullptr;
  }
  const char *report = std::getenv("ARBITER_ARENA_REPORT");
  if (report && std::strcmp(report, "0") && std::strcmp(report, "1")) {
    fail("config-report", EINVAL);
    return nullptr;
  }
  auto *arena = new (std::nothrow) Arena{};
  if (!arena) {
    fail("arena-metadata", ENOMEM);
    return nullptr;
  }
  arena->mask = numa_allocate_nodemask();
  if (!arena->mask) {
    delete arena;
    fail("numa-mask", ENOMEM);
    return nullptr;
  }
  numa_bitmask_clearall(arena->mask);
  numa_bitmask_setbit(arena->mask, node);
  arena->node = node;
  arena->pageSize = page;
  arena->alignment = alignment;
  if (const char* raw = std::getenv("ARBITER_PLACEMENT_STRIPE_PAGES")) {
    errno = 0;
    unsigned long count = std::strtoul(raw, &end, 10);
    if (!*raw || errno || *end || (count && (count < 16 || count > 4096))) {
      numa_free_nodemask(arena->mask);
      delete arena;
      fail("config-stripe-pages", EINVAL);
      return nullptr;
    }
    arena->stripePages = count;
  }
  arena->reportEnabled = report && std::strcmp(report, "1") == 0;
  arena->alloc = mapExtent;
  arena->split = splitExtent;
  arena->merge = mergeExtents;
  arena->purge_forced = purgeExtent;
  if (std::getenv("ARBITER_ARENA_RESERVE_BYTES") ||
      std::getenv("ARBITER_ARENA_SLAB_BYTES"))
    std::fprintf(stderr,
                 "arbiter-arena: RESERVE_BYTES/SLAB_BYTES are obsolete; "
                 "extents grow on demand (use a process memory limit)\n");
  activeArena.store(arena, std::memory_order_release);
  std::atexit([] { activeArena.load()->report(); });
  return arena;
}

Arena *getArena() {
  struct Init {
    Arena *arena = Arena::create();
    AllocationError error = lastError;
  };
  static const Init init;
  if (!init.arena)
    lastError = init.error;
  return init.arena;
}

template <typename T> T stat(unsigned arena, const char *field) {
  char key[96];
  std::snprintf(key, sizeof(key), "stats.arenas.%u.%s", arena, field);
  T value;
  size_t bytes = sizeof(value);
  int err = mallctl(key, &value, &bytes, nullptr, 0);
  if (err) {
    std::fprintf(stderr, "arbiter-arena: cannot read %s: %s\n", key,
                 std::strerror(err));
    std::abort(); // A requested validation report must not silently omit data.
  }
  return value;
}

void Arena::report() {
  if (!reportEnabled)
    return;
  uint64_t epoch = 1;
  if (mallctl("epoch", nullptr, nullptr, &epoch, sizeof(epoch)) != 0)
    std::abort();
  std::map<uintptr_t, Extent> ranges;
  {
    std::lock_guard<std::mutex> lock(extentMutex);
    ranges = extents;
  }
  uint64_t allocations = 0, frees = 0, assigned = 0;
  for (uint32_t id = 0; id <= kMaxSiteId; ++id) {
    Site *site = sites[id].load(std::memory_order_acquire);
    if (!site)
      continue;
    unsigned index = site->arena;
    uint64_t a = stat<uint64_t>(index, "small.nmalloc") +
                 stat<uint64_t>(index, "large.nmalloc");
    uint64_t f = stat<uint64_t>(index, "small.ndalloc") +
                 stat<uint64_t>(index, "large.ndalloc");
    size_t liveBytes = stat<size_t>(index, "small.allocated") +
                       stat<size_t>(index, "large.allocated");
    uint64_t bytes = 0;
    for (const auto &range : ranges)
      if (range.second.arena == index)
        bytes += range.second.size;
    std::fprintf(stderr,
                 "arbiter-arena-site site=%u object_bytes=%" PRIu64
                 " allocations=%" PRIu64 " frees=%" PRIu64 " live=%" PRIu64
                 " allocated_bytes=%zu assigned_bytes=%" PRIu64 "\n",
                 id, site->mixedSizes.load() ? 0 : site->firstSize, a, f, a - f,
                 liveBytes, bytes);
    if (site->placement)
      std::fprintf(stderr,
                   "arbiter-placement-site site=%u local_node=%d target_node=%d"
                   " target_percent=%u target_limit_bytes=%" PRIu64
                   " target_assigned_bytes=%" PRIu64 "\n",
                   id, site->placement->localNode, node,
                   site->placement->percent, site->placement->limit,
                   site->targetAssigned.load(std::memory_order_relaxed));
    allocations += a;
    frees += f;
    assigned += bytes;
  }
  std::fprintf(
      stderr,
      "arbiter-arena-summary node=%d allocator=jemalloc backing=demand"
      " slot_alignment=%zu assigned_bytes=%" PRIu64 " allocations=%" PRIu64
      " frees=%" PRIu64 " live=%" PRIu64 " fallback_allocations=0\n",
      node, alignment, assigned, allocations, frees, allocations - frees);
  reportResidency(ranges);
}

void Arena::reportResidency(const std::map<uintptr_t, Extent> &ranges) {
  constexpr size_t batch = 512;
  unsigned char resident[batch];
  void *pages[batch];
  int status[batch];
  std::vector<uint64_t> counts(numa_max_node() + 1, 0);
  uint64_t total = 0, errors = 0, mincoreErrors = 0, zeroPages = 0;
  for (const auto &range : ranges) {
    for (size_t offset = 0; offset < range.second.size;
         offset += batch * pageSize) {
      auto *base = reinterpret_cast<unsigned char *>(range.first + offset);
      size_t bytes = std::min(batch * pageSize, range.second.size - offset);
      if (mincore(base, bytes, resident) != 0) {
        ++mincoreErrors;
        errors += bytes / pageSize;
        continue;
      }
      size_t n = 0;
      for (size_t i = 0; i < bytes / pageSize; ++i)
        if (resident[i] & 1)
          pages[n++] = base + i * pageSize;
      if (!n)
        continue;
      if (move_pages(0, n, pages, nullptr, status, 0) != 0) {
        errors += n;
        continue;
      }
      for (size_t i = 0; i < n; ++i)
        if (status[i] >= 0 && static_cast<size_t>(status[i]) < counts.size()) {
          ++counts[status[i]];
          ++total;
        } else if (status[i] == -EFAULT &&
                   mincore(pages[i], pageSize, resident) == 0) {
          // move_pages reports EFAULT for the kernel's shared zero page.
          // Check the mapping still exists; it has no private NUMA page yet.
          ++zeroPages;
        } else {
          ++errors;
        }
    }
  }
  int majority =
      total ? std::max_element(counts.begin(), counts.end()) - counts.begin()
            : -1;
  std::fprintf(stderr,
               "arbiter-arena-residency resident_pages=%" PRIu64
               " resident_bytes=%" PRIu64 " majority_node=%d"
               " query_error_pages=%" PRIu64 " mincore_error_batches=%" PRIu64
               " zero_pages=%" PRIu64,
               total, total * pageSize, majority, errors, mincoreErrors,
               zeroPages);
  for (size_t i = 0; i < counts.size(); ++i)
    if (counts[i])
      std::fprintf(stderr, " node%zu_pages=%" PRIu64, i, counts[i]);
  std::fputc('\n', stderr);
}
} // namespace

AllocationError arenaError() { return lastError; }

int setSitePlacement(uint32_t id, int localNode, unsigned percent,
                     uint64_t limit) {
  if (id > kMaxSiteId || percent > 100 ||
      localNode < 0 || numa_available() < 0 || localNode > numa_max_node() ||
      !numa_bitmask_isbitset(numa_all_nodes_ptr, localNode)) {
    errno = EINVAL;
    return -1;
  }
  Arena *arena = getArena();
  if (!arena)
    return -1;
  if (!arena->stripePages && percent != 0 && percent != 50 && percent != 100) {
    errno = EINVAL;
    return -1;
  }
  std::lock_guard<std::mutex> lock(arena->siteMutex);
  if (arena->sites[id].load(std::memory_order_acquire) ||
      arena->placements.count(id)) {
    errno = EBUSY;
    return -1;
  }
  bitmask *local = numa_allocate_nodemask();
  bitmask *interleaved = numa_allocate_nodemask();
  if (!local || !interleaved) {
    if (local) numa_free_nodemask(local);
    if (interleaved) numa_free_nodemask(interleaved);
    errno = ENOMEM;
    return -1;
  }
  numa_bitmask_clearall(local);
  numa_bitmask_setbit(local, localNode);
  numa_bitmask_clearall(interleaved);
  numa_bitmask_setbit(interleaved, localNode);
  numa_bitmask_setbit(interleaved, arena->node);
  try {
    arena->placements.emplace(id, Placement{percent, limit, localNode,
                                            local, interleaved});
  } catch (const std::bad_alloc &) {
    numa_free_nodemask(local);
    numa_free_nodemask(interleaved);
    errno = ENOMEM;
    return -1;
  }
  return 0;
}

void *arenaAllocate(uint64_t size, uint64_t align, uint32_t siteId) {
  lastError = {nullptr, 0};
  if (size > static_cast<uint64_t>(std::numeric_limits<ptrdiff_t>::max()))
    return fail("size", ENOMEM);
  if (siteId > kMaxSiteId)
    return fail("site-id", EINVAL);
  if (align &&
      (!powerOfTwo(align) || align > std::numeric_limits<size_t>::max()))
    return fail("alignment", EINVAL);
  Arena *arena = getArena();
  if (!arena)
    return nullptr;
  Site *site = arena->sites[siteId].load(std::memory_order_acquire);
  if (!site) {
    std::lock_guard<std::mutex> lock(arena->siteMutex);
    site = arena->sites[siteId].load(std::memory_order_relaxed);
    if (!site) {
      site = new (std::nothrow) Site{};
      if (!site)
        return fail("site-metadata", ENOMEM);
      *static_cast<extent_hooks_t *>(site) = *arena;
      site->owner = arena;
      auto policy = arena->placements.find(siteId);
      if (policy != arena->placements.end())
        site->placement = &policy->second;
      extent_hooks_t *hooks = site;
      size_t len = sizeof(site->arena);
      int error =
          mallctl("arenas.create", &site->arena, &len, &hooks, sizeof(hooks));
      if (error) {
        delete site;
        return lastError.stage ? nullptr : fail("arenas.create", error);
      }
      site->firstSize = size;
      arena->sites[siteId].store(site, std::memory_order_release);
    }
  }
  if (size != site->firstSize)
    site->mixedSizes.store(true, std::memory_order_relaxed);
  int flags = MALLOCX_ARENA(site->arena) | MALLOCX_TCACHE_NONE |
              MALLOCX_ALIGN(std::max<uint64_t>(align, arena->alignment));
  // mallocx forbids zero; a zero-size C/C++ request still gets a freeable
  // pointer.
  void *ptr = mallocx(size ? size : 1, flags);
  if (!ptr && !lastError.stage)
    fail("mallocx", ENOMEM);
  return ptr;
}

bool arenaDeallocate(void *ptr) {
  Arena *arena = activeArena.load(std::memory_order_acquire);
  if (!arena)
    return false;
  {
    std::lock_guard<std::mutex> lock(arena->extentMutex);
    auto it = arena->extents.upper_bound(reinterpret_cast<uintptr_t>(ptr));
    if (it == arena->extents.begin())
      return false;
    --it;
    if (reinterpret_cast<uintptr_t>(ptr) - it->first >= it->second.size)
      return false;
  }
  // As with free(), ptr must be a live allocation start. We deliberately leave
  // invalid/double-free diagnostics to allocator debugging tools, not a bitmap.
  dallocx(ptr, MALLOCX_TCACHE_NONE);
  return true;
}

// Anonymous mmap stays a real mapping, so ordinary/partial munmap needs no
// ownership table. MOVE handles pages faulted early by MAP_POPULATE/LOCKED;
// STRICT rejects a mapping if those pages cannot reach the requested node.
void *arenaMap(uint64_t size, int prot, int flags) {
  lastError = {nullptr, 0};
  Arena *arena = getArena();
  if (!arena)
    return MAP_FAILED;
  // Only private anonymous mappings can use this per-range NUMA contract.
  if (!size || size > std::numeric_limits<size_t>::max() ||
      !(flags & MAP_ANONYMOUS) || (flags & MAP_TYPE) != MAP_PRIVATE ||
      (flags & (MAP_FIXED | MAP_FIXED_NOREPLACE))) {
    fail("mmap-arguments", EINVAL);
    return MAP_FAILED;
  }
  void *ptr = mmap(nullptr, size, prot, flags, -1, 0);
  if (ptr == MAP_FAILED) {
    fail("mmap", errno);
    return ptr;
  }
  return arena->bind(ptr, size, MPOL_MF_MOVE | MPOL_MF_STRICT) ? ptr
                                                               : MAP_FAILED;
}
} // namespace arbiter::runtime
#else
namespace arbiter::runtime {
AllocationError arenaError() { return {"numa-unavailable", ENOSYS}; }
void *arenaAllocate(uint64_t, uint64_t, uint32_t) { return nullptr; }
bool arenaDeallocate(void *) { return false; }
void *arenaMap(uint64_t, int, int) { return MAP_FAILED; }
} // namespace arbiter::runtime
#endif

extern "C" int arbiter_set_site_placement(uint32_t id, int local_node,
                                          unsigned percent, uint64_t limit) {
#if ARBITER_HAS_NUMA_ARENA
  return arbiter::runtime::setSitePlacement(id, local_node, percent, limit);
#else
  errno = ENOSYS;
  return -1;
#endif
}
#endif

#ifdef CXL_API_IMPLEMENTATION
// ---- runtime/arbiter_runtime_site.cpp ----

#include <cerrno>
#include <cinttypes>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <sys/mman.h>

// libstdc++ hides the sized deallocation declarations unless the translation
// unit is compiled with -fsized-deallocation. The ABI symbols still exist and
// must be called exactly when the LLVM pass rewrites an existing call.
extern "C" void arbiter_abi_delete_sized(void *, size_t) noexcept
    __asm__("_ZdlPvm");
extern "C" void arbiter_abi_delete_sized_aligned(void *, size_t,
                                                 std::align_val_t) noexcept
    __asm__("_ZdlPvmSt11align_val_t");
extern "C" void arbiter_abi_delete_array_sized(void *, size_t) noexcept
    __asm__("_ZdaPvm");
extern "C" void
arbiter_abi_delete_array_sized_aligned(void *, size_t,
                                       std::align_val_t) noexcept
    __asm__("_ZdaPvmSt11align_val_t");

namespace {
void diagnose(const char *api, uint64_t size, uint64_t align, uint32_t site,
              arbiter::runtime::AllocationError error) {
  const char *node = std::getenv("ARBITER_TARGET_NODE");
  std::fprintf(stderr,
               "arbiter-allocation-failure api=%s site=%u bytes=%" PRIu64
               " alignment=%" PRIu64 " target_node=%s stage=%s errno=%d (%s)\n",
               api, site, size, align, node ? node : "unset", error.stage,
               error.code, std::strerror(error.code));
  errno = error.code;
}

void *allocate(const char *api, uint64_t size, uint64_t align, uint32_t site) {
  void *ptr = arbiter::runtime::arenaAllocate(size, align, site);
  if (!ptr)
    diagnose(api, size, align, site, arbiter::runtime::arenaError());
  return ptr;
}
} // namespace

extern "C" void *arbiter_alloc_site(uint64_t size, uint64_t align,
                                    uint32_t site_id, uint32_t reserved) {
  (void)reserved;
  return allocate("malloc", size, align, site_id);
}

extern "C" void *arbiter_new_site(uint64_t size, uint64_t align,
                                  uint32_t site_id, uint32_t reserved) {
  (void)reserved;
  for (;;) {
    if (void *ptr = allocate("new", size, align, site_id))
      return ptr;
    std::new_handler handler = std::get_new_handler();
    if (!handler)
      throw std::bad_alloc();
    handler(); // May release memory, throw, or terminate; retry the same arena.
  }
}

extern "C" void *arbiter_new_nothrow_site(uint64_t size, uint64_t align,
                                          uint32_t site_id, uint32_t reserved) {
  try {
    return arbiter_new_site(size, align, site_id, reserved);
  } catch (...) {
    return nullptr;
  }
}

extern "C" void *arbiter_calloc_site(uint64_t count, uint64_t elem_size,
                                     uint64_t align, uint32_t site_id,
                                     uint32_t reserved) {
  (void)reserved;
  if (elem_size && count > std::numeric_limits<size_t>::max() / elem_size) {
    diagnose("calloc", 0, align, site_id, {"size-overflow", ENOMEM});
    return nullptr;
  }
  uint64_t size = count * elem_size;
  void *ptr = allocate("calloc", size, align, site_id);
  if (ptr)
    std::memset(ptr, 0, static_cast<size_t>(size));
  return ptr;
}

extern "C" void *arbiter_mmap_site(uint64_t size, int prot, int mmap_flags,
                                   uint32_t site_id, uint32_t reserved) {
  (void)reserved;
  void *ptr = arbiter::runtime::arenaMap(size, prot, mmap_flags);
  if (ptr == MAP_FAILED)
    diagnose("mmap", size, 0, site_id, arbiter::runtime::arenaError());
  return ptr;
}

extern "C" void arbiter_free_maybe(void *ptr) {
  int saved = errno;
  if (ptr && !arbiter::runtime::arenaDeallocate(ptr))
    std::free(ptr);
  errno = saved;
}

extern "C" void arbiter_cxx_delete_maybe(void *ptr) {
  if (!ptr || arbiter::runtime::arenaDeallocate(ptr))
    return;
  ::operator delete(ptr);
}

extern "C" void arbiter_cxx_delete_sized_maybe(void *ptr, uint64_t size) {
  if (!ptr || arbiter::runtime::arenaDeallocate(ptr))
    return;
  arbiter_abi_delete_sized(ptr, static_cast<size_t>(size));
}

extern "C" void arbiter_cxx_delete_aligned_maybe(void *ptr, uint64_t align) {
  if (!ptr || arbiter::runtime::arenaDeallocate(ptr))
    return;
  ::operator delete(ptr, static_cast<std::align_val_t>(align));
}

extern "C" void arbiter_cxx_delete_sized_aligned_maybe(void *ptr, uint64_t size,
                                                       uint64_t align) {
  if (!ptr || arbiter::runtime::arenaDeallocate(ptr))
    return;
  arbiter_abi_delete_sized_aligned(ptr, static_cast<size_t>(size),
                                   static_cast<std::align_val_t>(align));
}

extern "C" void arbiter_cxx_delete_array_maybe(void *ptr) {
  if (!ptr || arbiter::runtime::arenaDeallocate(ptr))
    return;
  ::operator delete[](ptr);
}

extern "C" void arbiter_cxx_delete_array_sized_maybe(void *ptr, uint64_t size) {
  if (!ptr || arbiter::runtime::arenaDeallocate(ptr))
    return;
  arbiter_abi_delete_array_sized(ptr, static_cast<size_t>(size));
}

extern "C" void arbiter_cxx_delete_array_aligned_maybe(void *ptr,
                                                       uint64_t align) {
  if (!ptr || arbiter::runtime::arenaDeallocate(ptr))
    return;
  ::operator delete[](ptr, static_cast<std::align_val_t>(align));
}

extern "C" void arbiter_cxx_delete_array_sized_aligned_maybe(void *ptr,
                                                             uint64_t size,
                                                             uint64_t align) {
  if (!ptr || arbiter::runtime::arenaDeallocate(ptr))
    return;
  arbiter_abi_delete_array_sized_aligned(ptr, static_cast<size_t>(size),
                                         static_cast<std::align_val_t>(align));
}

extern "C" int arbiter_munmap_maybe(void *ptr, uint64_t size) {
  if (size > std::numeric_limits<size_t>::max()) {
    errno = EINVAL;
    return -1;
  }
  return munmap(ptr, static_cast<size_t>(size));
}
#endif

#ifdef CXL_PLACEMENT_IMPLEMENTATION
// ---- placement.cpp ----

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
#endif

#ifdef CXL_ALLOCATION_IMPLEMENTATION
// ---- allocation.cpp ----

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
#endif

#endif // MICROBENCHMARK_SUPPORT_H
