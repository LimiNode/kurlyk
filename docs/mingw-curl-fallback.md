# MinGW curl fallback qualification

The shared MinGW fallback uses
[`LimiNode/curl-8.24.0_1-win64-mingw`](https://github.com/LimiNode/curl-8.24.0_1-win64-mingw)
at immutable commit `6b3207decfb4a7b04b086ab47eb186e6784edf0c`.
The snapshot preserves the upstream curl-for-win package layout, including
`bin/libcurl-x64.dll`, `lib/libcurl.dll.a`, headers and licenses.
Package provenance and archive checksums are recorded in that repository. The
qualification verified all 367 official file payloads against the upstream ZIP
and checked 123 entries from `BUILD-HASHES.txt`.

The qualified runtime reports curl 8.24.0 and LibreSSL 4.4.1. The curl DLL uses
its packaged TLS backend; Kurlyk's separate OpenSSL dependency still serves
other library functionality. The archive has no CA bundle; the application must
provision a trusted bundle and select it as required by its deployment. Copying
the curl DLL alone does not configure CA discovery.

This changes only the MinGW shared fallback. Existing package discovery takes
precedence over fallback selection. Static MinGW fallback remains unsupported,
and the unqualified MSVC fallback remains pinned to its previous snapshot.
The existing Windows system curl minimum remains unchanged.

## Validation

Validation uses MinGW gcc/g++, C++11/17 and the MinGW Makefiles generator.
Force the fallback with `CMAKE_DISABLE_FIND_PACKAGE_CURL=ON` and enable
`KURLYK_USE_FALLBACK_CURL=ON`; otherwise a system curl may satisfy discovery.
Run the local HTTP, retry/streaming, body-limit, cancellation, backpressure and
lifecycle integration tests, and compile a repository HTTP example in both
language modes. Native DLL load and HTTPS/CA behavior are qualified separately
in the snapshot repository.

The pinned Simple-WebSocket-Server commit must be available when reproducing
full integration tests. If the remote does not serve the recorded gitlink,
recover that exact object from an existing checkout rather than changing the
submodule version during curl validation.

The [receive-memory and cancellation proposal](proposals/http-receive-memory-and-cancellation.md)
is a separate future contract discussion and adds no runtime behavior.

Observed qualification result: all 15 integration targets build; 13 tests pass.
`request_group_cancel_test` and `sequential_rate_limit_test` fail their expected
status-499 assertions on this machine. Replacing only the runtime DLL with the
previous snapshot at `5a639c3fbe1c322a9048f4d54f66ba48f48a2d7d`
reproduces both failures. The tests target loopback port 80 without starting a
server; the precise cause remains unconfirmed. These failures are not waived as
passes. The repository HTTP example compiles with actual `-std=gnu++11` and
`-std=gnu++17` flags against the new fallback.
