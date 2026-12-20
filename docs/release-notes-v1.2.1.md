# Kurlyk 1.2.1

This patch release separates network admission accounting from callback
completion accounting for `HttpClient::set_max_in_flight()`.

## Callback re-entrancy

When a request reaches its final response, Kurlyk now releases its per-client
network admission slot before invoking the user callback. A callback may submit
the next request immediately, including when `max_in_flight` is `1`. The usual
queue limit and concurrent submissions still apply.

The existing completion contract is unchanged. The group-completion count and
`HttpClient::in_flight_requests()` remain active until the final callback
returns. `wait_requests()` still waits for all final callbacks in the group.
Sequential rate-limit tokens also remain held through the callback and are
released by the existing completion path.

When callback A submits B under a limit of one, `in_flight_requests()` can
report two until A returns. Only B occupies a network slot. A third request
is rejected while B holds that slot. See [the state transitions](architecture.md#http-completion).

Both counts share a group entry. Queue insertion commits them together.
If submission throws, no new work is counted and an existing group keeps
its previous state, including any running handler.

Future requests retain their existing behavior. Their admission and group
completion accounting are released before the future is published.

## Compatibility

No public API signatures changed. The release preserves C++11 and C++17
consumers and the documented callback, future, retry, cancellation and
shutdown contracts.

## Verification

The integration tests exercise queue insertion failure for new and existing
groups, reentrant submission, competing callers, retry and streaming limits,
and callback and future completion with manual and background processing.
