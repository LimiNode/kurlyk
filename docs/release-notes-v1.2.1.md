# Kurlyk 1.2.1

[Released on 28 December 2026](https://github.com/LimiNode/kurlyk/releases/tag/v1.2.1).

Kurlyk 1.2.1 preserves the [1.2.0 admission contract](release-notes-v1.2.0.md#migration-from-111).
No changes to client configuration or public API signatures are required.

## HTTP admission

A callback request holds its slot through retries, streaming and the final
callback, even if the callback throws. While that callback runs, a client
with `max_in_flight == 1` rejects a second request from any thread, including
the callback itself. The rejected callback is never invoked. The future
overload immediately returns a ready response with status 0 and
`QueueLimitExceeded`.

For an accepted future, Kurlyk releases the sequential token and updates
the group counts before publishing the response. `wait_requests()` still
covers all final callbacks and accepted futures in the group. Never block
the processing thread waiting for its own group.

## Migration from the review build

Users of the unreleased `8f7b923` revision could submit a successor as soon
as a final callback began. Applications relying on that timing can wait for
group completion on another thread or allow a second slot and use a shared
sequential rate limit to serialize transfers. The global queue limit still
applies. See [HTTP completion](architecture.md#http-completion).

## Internal accounting

The manager stores admission and outstanding counts in one group entry.
It advances both counts and the request token only after queue insertion
succeeds. If insertion throws, the group retains its previous state and
any registered waiters. Both counts are settled under the same lock.
