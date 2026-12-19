# Kurlyk 1.2.1

This patch release separates network admission accounting from callback
completion accounting for `HttpClient::set_max_in_flight()`.

## Callback re-entrancy

When a request reaches its final response, Kurlyk now releases its per-client
network admission slot before invoking the user callback. A callback may submit
the next request immediately, including when `max_in_flight` is `1`.

The existing completion contract is unchanged. The group-completion count and
`HttpClient::in_flight_requests()` remain active until the final callback
returns. `wait_requests()` still waits for all final callbacks in the group.
Sequential rate-limit tokens also remain held through the callback and are
released by the existing completion path.

Future requests retain their existing behavior. Their admission and group
completion accounting are released before the future is published.

## Compatibility

No public API signatures changed. The release preserves C++11 and C++17
consumers and the documented callback, future, retry, cancellation and
shutdown contracts.

## Verification

The release candidate adds an integration test covering a final callback that
submits another request with `max_in_flight == 1`, while checking that group
completion remains busy during the callback. Existing future, cancellation and
rate-limit integration tests remain applicable.
