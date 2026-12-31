<!-- Part of the dispenso roadmap; index at ../roadmap.md -->

# Roadmap: allocators

`SmallBufferAllocator`, `PoolAllocator`, and a possible scalable allocator.

## Planned

| Feature | Description | Priority |
|---------|-------------|----------|
| Scalable allocator | Custom allocator for containers like ConcurrentVector. Large buffers are now cached per NUMA node (`detail::bufferAlloc`); what remains is concurrent growth of mid-size buffers. System allocators show opposing strengths: tcmalloc is best for ConcurrentVector's geometrically-growing variable-size buffers under contention, while jemalloc is best for fixed-size small allocations (SBA's pattern) but worst for ConcurrentVector. A purpose-built allocator can optimize for dispenso's specific patterns rather than relying on any single system allocator. | Medium |
| Small buffer budget defaults (2.1) | 2.0 made the small buffer allocator's sizes library-build budgets (`DISPENSO_SMALL_BUFFER_SLAB_BYTES`, default 4096; `DISPENSO_SMALL_BUFFER_THREAD_CACHE_BYTES`, default 2048; see `docs/building.md`, Memory budgets) and kept 1.x's sizes exactly: slabs of 8-32 KB per size class (about 140 KB if all seven classes are used), thread caches up to half a slab per class. Measure whether larger defaults help servers with many threads (fewer central-store trips on refill and flush) without costing small devices, across the benchmarks that allocate task closures (pipelines, graphs, futures, `mixed_workload`), on the Xeon, M5 and an Android phone. A change of defaults is a 2.x release note, not an API change. | Medium |

NUMA-aware allocation is tracked with the rest of the NUMA work in
[core_scheduling](core_scheduling.md).

## Backlog

- **Refresh the system-allocator comparison (2.1, with the container allocator work).** The [investigation](../investigations/smallbufferallocator_vs_system_malloc.md) predates 1.7's inline fast paths (alloc and free are a per-thread table pop or push, with no call into the library), which already did what its tcache TODO proposed. The 1.7 Linux run (112-thread Xeon, glibc, 32768 allocations) has `SmallBufferAllocator` 3.7x faster than `new`/`delete` for small buffers, 15x for medium and 24x for large, and 3.6x for small at 16 threads. Rerun against glibc, jemalloc, tcmalloc and mimalloc on the Xeon and an AMD box, and plan an optimization sprint only if one of them still wins on the sizes `OnceFunction`, graph nodes and futures use. `OnceFunction`'s 56-byte inline storage stays either way: no allocation at all, and the functor shares a line with its operations pointer.

### Code TODOs

Open `TODO` comments in the source, each named by file and function. See
[the README](../README.md#conventions) for how these are kept in step.

- **Return memory from `SmallBufferAllocator`** (`SmallBufferAllocator::recycleToCentralStore`, `dispenso/detail/small_buffer_allocator_impl.h`). Recycled buffers go to the central store and are never returned to the system. Decide whether some garbage collection is needed.
- **Return memory from `PoolAllocator`** (`PoolAllocatorT::dealloc`, `dispenso/pool_allocator.cpp`). Memory is released only at destruction. When ready chunks have stayed above some threshold for a while, the allocator could start tracking allocations and reassemble whole backing allocations to free. That makes allocation slower, but avoids keeping a burst's peak memory forever.

## Open investigations

- [SmallBufferAllocator vs system malloc](../investigations/smallbufferallocator_vs_system_malloc.md)
- [PoolAllocator thread-local optimization](../investigations/poolallocator_thread_local.md)
