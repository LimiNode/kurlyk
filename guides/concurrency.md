# Concurrency and Thread-Safety

Use this file when changing callback dispatch, mutex usage, shutdown/cancellation
logic, or any code that runs on `core::NetworkWorker`.

## Execution Model

- `core::NetworkWorker` owns one background processor in asynchronous mode.
  Manual mode grants one caller temporary ownership during a pump or drain.
- Manager processing, admitted HTTP callbacks and accepted cancellation
  acknowledgements share this processor. Nested and concurrent pumps do
  nothing. Avoid calling manager lifecycle methods outside the worker.
- See the [lifecycle table](../docs/architecture.md#lifecycle) for rejection,
  caller-side operations and legacy notifications after queue closure.

## Invariants

### Do Not Block the Worker

- Never perform heavy computation, synchronous I/O, or blocking waits inside
  `NetworkWorker::process()`, manager `process()` methods, or user callbacks.
- Keep callback bodies short; offload heavy work to another thread if needed.

### Mutex and Callback Ordering

- Do not call user callbacks while holding internal mutexes.
- Release locks before invoking `on_complete`, `on_error`, or streaming callbacks.
- This prevents deadlock when user code re-enters the library (e.g., chaining a
  new request inside a completion handler).

### Exception Safety in Callbacks

- Callbacks may throw. HTTP response and completion callback boundaries catch exceptions,
  dispatch them through the `NetworkWorker` error path, and continue processing.
- RAII guards inside `process()` must survive an exception without leaking state.

### Cancellation and Shutdown

- Serialize submission and cancellation cutoffs under the manager lock.
  Later members of the same group remain eligible for admission.
- Complete targeted requests before acknowledgements. Suppress further
  retries. Never wait for the processor from one of its callbacks.
- Only shutdown closes admission globally. The processor must drain every
  accepted notification before closing dispatch, including notifications
  posted by callbacks during the drain.
- Keep the atomic terminal claim ahead of callback delivery. Order token
  release and group updates according to the
  [callback and future contracts](../docs/architecture.md#http-completion).

### Rate-Limit Token Lifecycle

- `in_flight_token` is assigned at enqueue and committed in `allow_request()`.
- `release_request()` must run exactly once per successful commit.
- Retry logic must preserve the release callback across temporary denials;
  see `guides/rate-limiting-and-streaming.md` for the exact bug and fix.

### Handle Destructors

- `HttpRateLimitHandle` destructor may invoke `remove_limit_internal()`, which
  locks `m_mutex`. Therefore the destructor must never be called while already
  holding that mutex.

## Cross-References

- `guides/rate-limiting-and-streaming.md` — partitioned limits, sequential mode,
  token GC, and the retry-callback bug.
- `guides/codebase-orientation.md` — `NetworkWorker` design, layer rules, and
  safety invariants for public APIs.
