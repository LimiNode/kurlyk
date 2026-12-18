# Proposal: bounded HTTP receive memory and nonblocking targeted cancellation

Implemented in the 1.2.0 candidate. This document records the original design
questions. For the current contracts, see [receive memory](../http-receive-memory.md),
[cancellation](../architecture.md#http-cancellation) and
[shutdown](../architecture.md#lifecycle).

## Existing contracts

The HTTP transport already provides `max_response_body_bytes`, an optional
per-attempt budget for bytes delivered to the libcurl write callback. Its default
is unlimited. Exceeding it reports `ResponseTooLarge` without retrying, including
for streaming requests. This bounds accepted body bytes, rather than total
retained receive memory. See [the body budget guide](../../guides/rate-limiting-and-streaming.md#response-body-budget).

Requests have individual `request_id` values and optional `group_id` values.
Requests created by one `HttpClient` share its group. Existing client cancellation
can wait for completion; callbacks run on the network worker and must return
promptly. See [HTTP cancellation](../architecture.md#http-cancellation).

## Requested behavior

A future opt-in hard receive-memory cap should define a measurable ownership
boundary and guarantee that memory owned within that boundary never exceeds the
configured finite cap. The contract must state whether it includes accumulated
body storage, streaming chunks, response headers, retained allocation capacity,
and queued response delivery. It must also distinguish memory retained by
application callbacks and libcurl internals from library-owned receive storage.
An accepted-byte count alone must not be documented as this memory guarantee.

Limit rejection should have a stable observable terminal outcome, with no
successful truncated response, no partial chunk delivery beyond the limit, and
no automatic retry that defeats the resource bound. Existing unlimited defaults,
body-byte limit semantics, streaming behavior and supported C++11/17 use must
remain compatible. An aggregate cap across simultaneous requests requires an
explicit policy; a per-request cap does not imply a process-wide bound.

A future nonblocking cancellation operation should return promptly after
accepting or rejecting a cancellation request, target one request or one explicit
group, and leave unrelated requests running. Acceptance and completed
cancellation must be distinguishable. Define behavior for unknown identifiers,
already completed requests, repeated cancellation, retry delays, callback-thread
calls, and manual processing mode. Preserve existing blocking APIs and their
completion semantics.

## Completion and accounting invariants

Each request must reach one terminal completion, release queue/admission and
sequential rate-limit ownership exactly once, and complete its group accounting
exactly once. Cancellation must include pending, active and retry-waiting work
without introducing retries after terminal cancellation. Existing retry budgets,
rate-limit charging, callback ordering and shutdown behavior must remain intact.
No proposal here authorizes changing worker scheduling or public API semantics.

## Acceptance evidence required before implementation is accepted

- Exercise exact-limit, over-limit, zero/unlimited and overflow-sized inputs;
  chunked, compressed, redirect and connection-close responses; streaming and
  ordinary delivery; headers and retained capacity according to the agreed scope.
- Demonstrate the declared memory bound under concurrent requests and callback
  retention, distinguishing measured library-owned storage from process RSS.
- Cancel pending, active and retry-waiting requests individually and by group;
  prove prompt return, eventual completion and continued unrelated progress.
- Cover cancel/completion races, duplicate calls, callback-thread use, manual
  processing and shutdown with one terminal callback and balanced accounting.
- Run existing body-limit, retry/streaming, backpressure, group cancellation,
  rate-limit and destructor regressions with C++11/17 compatibility checks.

This proposal specifies outcomes and verification obligations. API signatures,
implementation mechanisms and scheduling choices require a separate reviewed
change.
