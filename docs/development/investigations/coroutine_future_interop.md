# Coroutine and Future interop (2.1+)

**Context.** The coroutine stack (`Task`, `schedule_on`, `sync_wait`, awaiting
a `Future`) lands in 2.0 with interop in one direction only. A coroutine can
`co_await` a `Future`, but Future-based code can use a `Task`'s result only
through `sync_wait`, which blocks a thread. Awaiting a Future that is not yet
ready also goes through `Future::then()`.

Nobody has asked for tighter integration, and it is not needed for current
work. This note records what it could gain, so that the question can be
settled by measurement if it comes up, in particular if it would speed up
work dispenso already cares about: tree building, graph execution, pipelines.

## What we know (`future_patterns_benchmark`, 2026-12-22)

- A pool hop costs the same either way: `schedule_on` and a Future hop are
  both about 0.55 us on Linux. The cost is the queue and the wake, not the
  abstraction.
- Coroutine chains beat `Future::then()` chains by 13-80x, since a coroutine
  step neither allocates nor queues.
- `sync_wait` pays a full futex wake on every call: about +4.5 us on Linux and
  +11-14 us on an M5.
- A `then()` link costs about 0.5 us on Linux and 1.2 us on the M5.

## Candidates

1. **Waiter slot in the Future's state.** A suspended `co_await` would link
   its awaiter, which already lives in the coroutine frame, into the future
   with a compare-and-swap, and completion would resume the handle directly.
   Today each suspended await allocates a continuation future and a
   then-chain link, type-erases a callback and copies the input future.
   Estimated saving: a few hundred ns per suspended await, which matters only
   for code that awaits many fine-grained futures. It changes Future
   internals (the slot must cooperate with the then-chain on completion), so
   it belongs with the 2.1 Future work on slow `then()` chains.
2. **Non-blocking Task-to-Future bridge**, for example
   `toFuture(task, pool)`: a detached coroutine that completes a Future,
   instead of a thread blocked in `sync_wait`. The gain is mostly a thread
   that is not blocked, then the futex wake. It is cheap to build.
3. **Mixed composition**: `when_all` and `when_any` over Tasks and Futures
   without wrapping each Task. Mostly convenience.

## How to decide

Add `future_patterns` cases for awaiting N pending futures in a loop and for
a Task feeding `when_all` through a bridge, and compare them with the
Future-only and coroutine-only forms. Pursue a candidate only if it pays off
in a realistic workload (tree building, graph execution, pipelines), not
only in a microbenchmark.
