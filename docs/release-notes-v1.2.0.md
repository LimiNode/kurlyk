# Kurlyk 1.2.0

[Released on 18 December 2026](https://github.com/LimiNode/kurlyk/releases/tag/v1.2.0).

This release extends the header-only C++11/17 client with scoped cancellation, receive budgets and an optional HTTP listener while preserving the released client entry points and unlimited defaults.

## Choosing the HTTP API

| Need | API | Result |
|---|---|---|
| Keep the existing callback or future flow | `HttpClient::get`, `post`, `request` | Existing signatures and admission results |
| Keep a cancellation ID | `client.request_with_id(method, path, query, headers, body)` | Generated ID paired with the future |
| Keep an ID with a callback | Same call with a callback last | Admitted ID, or zero on rejection |
| Cancel without waiting | `try_cancel_request_by_id(id, ack)`, `try_cancel_requests_by_group_id(group, ack)`, `client.try_cancel_requests(ack)` | Registration boolean and optional later acknowledgement |
| Limit decoded body bytes | `set_max_response_body_bytes(bytes)` on a request or client | `ResponseTooLarge`, possibly with an accepted prefix |
| Bound receive staging per attempt | `set_max_receive_memory_bytes(bytes)` on a request or client | `ReceiveMemoryLimitExceeded`, empty payload |
| Share a receive budget | `kurlyk::set_max_total_receive_memory_bytes(bytes)` | False while any attempt is active or a setter is publishing a change |
| Bypass proxies for outbound HTTP | `client.set_direct_connection(true)` or `request.direct_connection = true` | Disables explicit and environment proxy routing on that request |

The [C++11 cancellation example](../examples/cancel_http_requests.cpp) runs
offline. Acknowledgement means the targeted requests have settled. The
response records which outcome won a cancellation race. Zero, stale and
duplicate IDs can all be acknowledged. Group cancellation takes a snapshot
at registration. A later submission can reuse the same group.

### Receive memory

Each limit defaults to zero. A finite receive budget charges exact staging
blocks, including headers, and reserves space for the overlapping public
output. Rejection is terminal even when the HTTP status was 200 or the retry
policy would allow another attempt. Use `max_total_receive_memory_bytes()`,
`receive_memory_bytes()` and `peak_receive_memory_bytes()` in namespace
`kurlyk` to inspect the policy and charges.

The hard bound covers dynamic staging allocations. Public STL container
conversion uses a reserve and capacity checks. Temporary STL allocations,
fixed control objects, the transport, TLS, system buffers and responses held
by the application lie outside that bound. The [memory contract](http-receive-memory.md)
defines the accounting formula and handoff point. Set a separate count limit
for outstanding requests and a separate timeout for slow peers.

## Migration from 1.1.1

1. Rebuild all translation units with the same Kurlyk headers and feature
   macros. Use a shared CMake target for consumers. New `HttpRequest` fields
   follow the released aggregate prefix. If migrating from an intermediate
   main snapshot with a body limit inserted before the timeouts, use named
   assignments for those fields. No binary layout compatibility is assumed.
2. Check the submission result before waiting for a callback. Rejected
   callbacks stay silent. A rejected future is immediately ready with
   status 0 and its admission error. A successful wait on an admitted
   future now observes release of that request's sequential token and
   group slot. The final callback path keeps the slot until the callback
   returns, including when it throws.
3. Treat zero-ID cancellation, cancellation of an empty group and idle
   manager waiters as asynchronous during normal operation. In 1.1.1 these
   paths could run inline. Keep captures alive until delivery. Never wait
   on a future from the processor. A streaming transfer stops retrying once
   it accepts body bytes, including when using the future API.
4. Choose background or manual mode at startup. Manual callers must pump
   `process()` to advance asynchronous operations. Blocking client cancellation
   and destruction can pump on the calling thread in manual mode. On the
   processor they defer cancellation until control returns to the worker.
   Avoid holding a lock needed by callbacks during a blocking call.
5. Use `deinit()` or `shutdown()` for final shutdown. The old manager shutdown
   already closed HTTP admission permanently. The worker now serializes that
   drain and ignores recursive pumps. Once stopping starts, new `try_cancel_*`
   calls return false without a callback. Only legacy cancellation and idle
   notifications fall back to inline delivery after dispatch closes.
   See the [complete lifecycle table](architecture.md#lifecycle).

The version remains a minor update because the released client entry points,
aggregate prefix and unlimited defaults are preserved. Code that relied on
the timing of the earlier inline shortcuts needs the adjustments above.

## Builds and dependencies

- Provide existing CMake targets or local checkouts and set
  `KURLYK_ALLOW_DOWNLOADS=OFF` for offline configuration. Missing providers
  produce a configure error. Parent targets take precedence.
- Enable `KURLYK_HTTP_SERVER_SUPPORT=ON` to build the [HTTP listener](http-server.md).
  The installed `http_server` component has its own `kurlyk::http_server`
  target. It uses plain HTTP, an application-owned runner and abortive stop.
  The neutral `<kurlyk/http/server/data.hpp>` contracts are also available
  with the listener disabled. WebSocket, Auth and OAuth stay on the client
  target. The Emscripten adapter change is metadata only.
- Read the [pinned provider list](../guides/dependencies.md#pinned-sources)
  and [Windows deployment notes](mingw-curl-fallback.md). The shared x64
  Windows fallback keeps curl 8.24.0 and isolates its LibreSSL headers from
  the separate OpenSSL provider. Supply a suitable curl target for static
  linking. Supply the CA roots used by the selected TLS backend.
- Use the source tree or its installed CMake package to evaluate 1.2.0.
  The historical `ports/kurlyk` overlay fetches the published 1.1.0 archive.
  Its smoke check qualifies that overlay only.

## Verification

The [build guide](../guides/build-and-test.md) covers the test entry points.
[PR #61](https://github.com/LimiNode/kurlyk/pull/61) tracks the reviewed
revision and CI results. Its integration history includes
[#49](https://github.com/LimiNode/kurlyk/pull/49),
[#51](https://github.com/LimiNode/kurlyk/pull/51),
[#52](https://github.com/LimiNode/kurlyk/pull/52),
[#53](https://github.com/LimiNode/kurlyk/pull/53),
[#55](https://github.com/LimiNode/kurlyk/pull/55) and
[#56](https://github.com/LimiNode/kurlyk/pull/56).
The controlled loopback fixtures, CTest proxy isolation and Windows curl
pin from [#59](https://github.com/LimiNode/kurlyk/pull/59),
[#60](https://github.com/LimiNode/kurlyk/pull/60) and
[#57](https://github.com/LimiNode/kurlyk/pull/57) remain in place.
