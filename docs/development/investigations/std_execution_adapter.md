# Opt-in std::execution adapter (2.1+)

**Context.** C++26 adds `std::execution` (P2300): schedulers say where work
runs, senders describe work lazily, and algorithms (`then`, `let_value`,
`when_all`, `bulk`, `starts_on`, `continues_on`,
`std::this_thread::sync_wait`) compose them. Alongside it come
`std::execution::task` (P3552), a standard coroutine type, and
`parallel_scheduler` (P2079), whose backend implementations may let users
replace. NVIDIA's stdexec is the main implementation today; standard library
support is partial (as of late 2026; recheck before starting).

Not a priority, and nobody has asked for it. The interest is adoption: with
an adapter, a dispenso pool is a fast execution resource for a standard
model rather than one more API to learn.

## Shape

Opt-in, as the coroutines are: a separate header (for example
`dispenso/execution.h`) that does nothing unless the build has C++20 (with
stdexec) or a C++26 standard library with `<execution>` senders. The core
library keeps its C++17 floor and gains no dependency.

## Possible benefits

- **Interoperability.** A `ThreadPool` as a scheduler works with every sender
  algorithm and every library that speaks senders, including stdexec's GPU
  schedulers (for example, run on the GPU, then continue on a dispenso pool).
- **Algorithms for free.** `sync_wait`, `when_all`, `then`, `let_value`,
  structured concurrency and stop-token cancellation on dispenso pools,
  without dispenso writing them.
- **`bulk` on fork-join jobs.** A scheduler can customize `bulk`; mapping it
  to `parallel_for` would give generic sender code dispenso's loop
  performance, its strongest area.
- **`parallel_scheduler` backend**, if standard libraries allow replacing it:
  dispenso under code that never names dispenso. The largest reach, and the
  least certain.

## Known friction

- **Inline execution.** A scheduler's `schedule()` is expected to complete
  on that scheduler's resource; dispenso's `schedule()` may run work inline
  on a busy caller. The adapter would use the `ForceQueuingTag` form and
  answer the forward-progress query accordingly.
- **Allocation per schedule.** Sender operation states are immovable and
  owned by the caller, designed for intrusive, allocation-free queueing.
  dispenso's queue stores `OnceFunction`s by value, so a naive adapter
  allocates on every schedule. Doing it well needs an intrusive queue entry:
  the same change as the intrusive `schedule_on` node (2.1 coroutine work)
  and the moodycamel replacement ([core scheduling](../roadmap/core_scheduling.md)).
- **Moving targets.** Names and customization rules changed late in
  standardization (`on` and `transfer` became `starts_on` and
  `continues_on`), and library support is incomplete, so there may be two
  targets (stdexec and the standard library) for a while.
- **Cost.** Heavy templates, compile time and error messages, and a test
  matrix across stdexec, libstdc++, libc++ and MSVC.
- **Overlap.** Futures, `TaskSet`, coroutine `Task`s and senders side by
  side need clear guidance on which to use when.

## Steps, if pursued

1. A minimal adapter on stdexec: `ThreadPool` as a scheduler, `bulk` mapped
   to `parallel_for`. Benchmark against stdexec's own thread pool and
   `parallel_scheduler`, and note the friction found.
2. An allocation-free schedule path, once the queue has intrusive entries.
3. A `parallel_scheduler` backend, only if standard libraries make it
   replaceable.
