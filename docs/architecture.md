# Architecture Guide

## System Map

```mermaid
graph TD
    include["include/"] --> core["core"]
    include --> http["http"]
    include --> websocket["websocket"]
    include --> types["types"]
    include --> utils["utils"]
    include --> startup["startup"]
    examples["examples/"]
    docs["docs/"]
```

The library is split into modules under `include/kurlyk` providing core infrastructure, HTTP and WebSocket clients, shared types, utilities, and optional startup helpers. Example programs live in `examples/`, and additional documentation resides in `docs/`.

## Core Workflow

```mermaid
sequenceDiagram
    participant Client
    participant HttpClient
    participant Manager as HttpRequestManager
    participant Worker as NetworkWorker
    participant Curl as libcurl
    Client->>HttpClient: send_request()
    HttpClient->>Manager: enqueue
    Manager->>Worker: schedule
    Worker->>Curl: perform
    Curl-->>Worker: result
    Worker-->>Manager: dispatch
    Manager-->>HttpClient: callback
    HttpClient-->>Client: response
```

This flow illustrates how an HTTP request moves from the caller through `HttpClient`, into `HttpRequestManager`, and finally to `NetworkWorker`, which delegates to `libcurl`.

## Architectural Patterns & Invariants

- Header-only design keeps all functionality in headers; no compiled library.
- `NetworkWorker` serializes processing on the background worker or an exclusive manual processor. Keep callbacks short.
- HTTP and WebSocket managers apply rate limits and retries consistently.
- Error dispatch flows through `NetworkWorker`; maintain exception safety.
- Public APIs rely on value semantics and RAII.
- `WebSocketClient` acts as a facade over a backend selected at compile time, while event payloads keep the stable `IWebSocketSender` abstraction for follow-up actions.
- Configuration is compile-time via macros with minimal defaults.
- Code remains portable across C++11/17 compilers and network stacks.

## Flow Control

Kurlyk now uses two separate control layers:

- Rate limiting controls when work is allowed to leave the library and hit the backend.
- Backpressure controls whether new work is admitted into selected queues.

HTTP rate limits are referenced through `HttpRateLimitHandlePtr`. Creating a limit stores a manager-owned handle, each request copies the handle it needs, and `remove_limit(...)` releases only the manager-owned reference. If pending, active, or retrying requests still hold copies, the physical limit data stays alive until those requests are destroyed. Code that depends on lifetime semantics should pass handles, not naked IDs; ID-based APIs are legacy lookup compatibility.

### Sequential Rate Limits

A rate limit can optionally operate in **sequential** mode. In this mode a limit enforces ordering in addition to the usual `count / period` pacing:

> While any request (including all of its retries) is still in-flight for a sequential limit, no *other* request sharing that limit may start. Retries of the *same* request are allowed.

This is implemented through an **in-flight token** mechanism rather than a global mutex, so that a long request (or one with multiple retries) does not stall unrelated requests that use a different limit.

#### Why an internal in-flight token instead of the public `request_id`?

`HttpRequest::request_id` is public API and may be set by the caller, reused, or left at `0`. Using it as the internal sequential lock key would create subtle bugs when two unrelated requests happen to share the same `request_id`. Instead, `HttpRequestManager` assigns a private monotonic `in_flight_token` to every `HttpRequestContext` when it is submitted. The token travels with the context through the entire lifecycle (`pending -> active -> failed -> pending -> ... -> done`) and is never exposed to callers.

#### Token release and terminal delivery

The context owns its request through completion. Before checking the limits
it arms the release function once, with access to the request's handles,
partition keys and private token. It survives temporary refusals and moves
between queues. An atomic exchange claims the **entire** terminal operation,
including delivery and accounting. Cleanup cannot repeat a user callback.

#### Why `allow_request()` is atomic

A single request may reference both a `general_limit` and a `specific_limit`. `allow_request()` must check *both* limits and update *both* of them, or update *neither*. If the first limit passed but the second did not, the request is rejected and no state change is left behind. This prevents a phantom sequential lock that would block the next request even though the current one never started.

#### Retry behaviour

A retry keeps its token and moves to the retry queue as soon as its attempt
finishes, even when a sibling in the same curl multi handle is still receiving.
The manager promotes it back to pending after the delay. A full admission
queue cannot block that promotion. A pending sibling may itself be waiting
for the retry's sequential token. The next attempt reuses the same token.

#### Legacy API compatibility

Legacy `allow_request(long, long)` and the handle-based overload without an explicit token both pass `token = 0`. A sequential limit with `token == 0` is treated as non-sequential for that call. This means old code that does not know about sequential mode continues to work unchanged; the sequential guarantee is only enforced for requests created through the new `HttpRequestManager` path where a token is generated.

### Admission

- `set_max_pending_requests()` gates **new** HTTP submissions against the
  pending queue. Already admitted retries can return to it.
- `HttpClient::set_max_in_flight()` checks the client's group under the same
  lock as insertion. Pending requests, active transfers, retries and final
  callbacks occupy slots. A prepared low-level request keeps its supplied group,
  including zero. Direct manager submissions bypass the client guard.
- WebSocket admission limits are per outbound send queue. Worker tasks,
  cancellation notifications and WebSocket event queues remain unbounded.
- [Receive budgets](http-receive-memory.md) control active HTTP response
  storage independently of queue depth, rate limits and accepted body bytes.

For each nonzero group, one entry holds `admitted` and `outstanding`.
The manager prepares the completion handlers first. It increments both
counts only after insertion into the pending queue succeeds, while holding
the same lock. A failed insertion removes only a newly created empty entry.
It preserves the group's previous counts and waiters, and leaves the
manager's next request token unchanged.

## HTTP Completion

A callback response with `stream_chunk == true` and `ready == false`
carries a body fragment. A response with both flags false can report an
intermediate state such as a failed attempt before a retry. The final
response has `ready == true` and `stream_chunk == false` for success,
failure and cancellation.

The request retains its slot and sequential token throughout the final
callback. When the callback exits, including by throwing, Kurlyk first
releases the sequential token. The manager then decrements `admitted` and
`outstanding` together under its lock. Forwarding the response to another
thread from a callback does not release the slot.

Assume the client has one request A, the global queue has room and no
other submissions compete. While A's final callback is running, the same
client applies its limit equally to the callback and to other threads.

| Client limit | Attempt to submit B | `in_flight_requests()` after the attempt |
| ---: | --- | ---: |
| 1 | Rejected immediately | 1 |
| 2 | Accepted into the second slot | 2 |

With a shared sequential limit, an admitted B waits for A's token before
starting. A client at capacity rejects B before it reaches the rate limiter.

For a future request, Kurlyk releases that request's sequential token
and updates the group count before publishing the response. Publication
and the group count update share the manager lock. The future represents
one request. Other requests can still be active, and transport cleanup
can continue after publication. A pre-admission rejection makes the
future ready immediately with the submission error.

A successful `wait_requests()` observes group completion after all
final callbacks have returned and all admitted results have been
published to their futures. Group waiters and error handlers run outside
the manager lock.

## HTTP Cancellation

`HttpClient::request_with_id(method, path, query, headers, content)` returns
an ID and a future. Its callback overload returns the admitted ID or zero.
A generated ID in a future pair can also accompany a ready rejection.
Low-level callers can assign IDs with `generate_request_id()` and
`generate_group_id()`. Keep IDs unique among live requests. Reusing an ID
can target multiple requests.

`try_cancel_request_by_id(id, ack)`, `try_cancel_requests_by_group_id(group, ack)`
and `HttpClient::try_cancel_requests(ack)` return a registration decision.
The acknowledgement is optional. These functions take the admission lock
briefly and can allocate. They never wait for the transfer, call `process()`,
or wait for a callback. They are unsuitable for hard real-time use.

- A return value of `true` means the processor will handle the intent. Zero,
  unknown and completed IDs are accepted no-ops while running. Zero never
  selects ungrouped requests. Each registered acknowledgement runs once.
- Under the admission lock the manager records a cutoff using the next
  private token. Later requests in a reused group survive the earlier intent.
  A subsequent cancellation can include those requests. Duplicate intents
  may be processed together, retaining every acknowledgement.
- Pending work covered by an intent stays out of dispatch. The processor
  detaches matching active transfers and removes delayed retries. An attempt
  already completing can win the race, including inside a streaming callback.
  A committed cancellation yields status 499 and `CancelledByUser`. An
  existing terminal receive error takes precedence.
- An acknowledgement follows settlement of its targets, including final
  callback return or future publication. It carries no outcome. Read the
  response to distinguish success, error and cancellation. An acknowledgement
  does not imply that a reused group is now idle.

`HttpClient::cancel_requests()` and destruction wait for outstanding client
work to settle when invoked off the processor. A manual caller may pump other
work during that wait. From a processor callback these operations schedule
cancellation and return to avoid waiting on themselves. Keep callback captures
alive through settlement. The free `cancel_request_by_id()` and
`cancel_requests_by_group_id()` functions keep their callback and future
overloads. Waiting on those futures requires a running processor.

## Lifecycle

Initialize before submitting work. Automatic startup is the default.
With `KURLYK_AUTO_INIT=0`, call `init(true)` or `init(false)` before client
construction and low-level calls. The first start chooses the mode. Startup
is one-shot. Both `deinit()` and `shutdown()` request the same final drain.

| Operation | Running | Stopping | Stopped |
|---|---|---|---|
| New HTTP submission | Subject to admission | Rejected with `ShuttingDown` | Rejected with `ShuttingDown` |
| Admitted response | Processor delivers chunks, retry attempts and one final result | Processor settles remaining requests | All results settled |
| New `try_cancel_*` | Accept, then acknowledge on processor | Return false, no callback | Return false, no callback |
| Earlier accepted cancellation | Processor handles it | Processor drains it | Already acknowledged |
| Legacy cancellation and idle waiter | Processor, including empty groups | Processor until dispatch closes | Immediate caller-thread notification |
| External stop | Request and await drain | Wait for that drain | Return immediately |

Running in background mode means one worker thread. A producer can race
the worker, so a callback may finish before the submission call returns,
without running inline on that producer's stack. In manual mode the thread
entering `process()` owns delivery for that pass. Concurrent and nested
pumps are ignored. If no pass is active, an external stop takes ownership
of the manual drain. A stop from a processor callback returns immediately.
The drain follows unwinding of that pass. It closes task admission while
observing an empty queue under the same lock. No extra dispatch thread is
created. After closure, the legacy inline fallback preserves its notification
and ready-future guarantees. Use `try_cancel_*` to require processor affinity
even if shutdown races the call.

An unadmitted request has no response callback. Check the returned boolean,
ID or `SubmitResult`. A rejected future is immediately ready with status 0
and `QueueLimitExceeded` or `ShuttingDown`. A null request that **was**
admitted completes on the processor with status 400. Pending and retrying
requests interrupted by shutdown retain the legacy 499 with `CURLE_OK`.
An interrupted active transfer reports 499 with `AbortedDuringDestruction`.
Always inspect both the HTTP status and the error code.

Manager registration, admission and task locks are released before invoking
user code. Idle waiters for an already empty group are queued while running.
The private promise used by `HttpClient::wait_requests()` can resolve an
already idle group immediately. On the processor, `wait_requests()` throws
`std::logic_error` and `wait_requests_for()` returns false. An off-processor
manual wait for a busy group requires another thread to pump it. Synchronous
request construction, authorization providers and reporting a caller-side
exception remain caller-side operations.

See the [offline C++11 example](../examples/cancel_http_requests.cpp) and
[1.2 migration notes](release-notes-v1.2.0.md#migration-from-111).
