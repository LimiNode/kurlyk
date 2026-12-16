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

## Recorded qualification

The functional dependency change was qualified at
`81a31a9a83099917ca7adbf06f96bb6a8626eb7f`. On 2026-12-15 the
[GitHub Actions run 49282089073](https://github.com/LimiNode/kurlyk/actions/runs/49282089073)
was verified as completed successfully with all 10/10 jobs. Its
[MinGW integration job](https://github.com/LimiNode/kurlyk/actions/runs/49282089073/job/151627255677)
passed all 15/15 tests, including `request_group_cancel_test` and
`sequential_rate_limit_test`. The matrix also exercised Linux C++11/17,
macOS, MSVC integration, package delivery, remote fallbacks, ODR and auth.
This evidence belongs to that exact functional revision; later documentation
commits do not retroactively change the tested source SHA.

The earlier local MinGW qualification built all 15 integration targets and
passed 13/15. The two cancellation tests failed their expected status-499
assertions. A focused repeat on 2026-12-15 reproduced both failures with the
new snapshot and with only the runtime DLL replaced by the previous snapshot
at `5a639c3fbe1c322a9048f4d54f66ba48f48a2d7d`. The new DLL was restored and
its hash rechecked. The repository HTTP example compiled with actual
`-std=gnu++11` and `-std=gnu++17` flags against the new fallback.

The [#58 investigation](https://github.com/LimiNode/kurlyk/issues/58)
reproduced the failures when nothing listened on loopback port 80. The
connection could fail before cancellation was processed. [PR #59](https://github.com/LimiNode/kurlyk/pull/59)
starts a local server, gates responses until cancellation and checks the
completed-request case separately. With those fixtures and the 8.24.0 fallback,
all 15 local MinGW Release integration tests passed with a clean proxy
environment on 2026-12-16. The original qualification results above predate
the fixture change.

[PR #60](https://github.com/LimiNode/kurlyk/pull/60) also isolates CTest
integration processes from inherited proxy variables. Without isolation,
a proxy could divert loopback requests or a loopback exclusion could bypass
the explicit CONNECT proxy test. In the combined MinGW Release build with
curl 8.24.0, all 15 tests passed in each of six proxy environments. The
library and the parent process retain their own proxy configuration.

## Dependency acquisition

Initialize pinned submodules from their public remotes before configuration:

```sh
git submodule update --init --depth 1 -- external/asio external/Simple-WebSocket-Server
```

A clean HTTPS checkout of the qualified kurlyk revision on 2026-12-15 fetched
all five direct submodules with `git submodule update --init --depth 1 --jobs 36`:

| Submodule | Exact fetched commit |
| --- | --- |
| Simple-WebSocket-Server | `de7cb7c39edd6b4178adcc3f5f17d219720b3cdb` |
| Asio | `03cf5f86a780dd102f1cdd3a59d1244d12143e46` |
| Simple-Web-Server (GitLab) | `546895a93a29062bb178367b46c7afb72da9881e` |
| JSON | `b1bb9fce0c9ae9db5cecf8e3bd78519ac70683ee` |
| Doxygen theme | `d52eafe3e9303399fda15661f3d7bb8fe3d7eabc` |

No local references, alternate object databases or object recovery were supplied.
A separate clean HTTPS RateWeaver checkout at
`e0ad27f87cbe67ecf954994ea0382a0cb5327bad` also fetched its exact nested
Asio/SWS gitlinks from the public remotes. The earlier SWS availability failure
was not reproduced on this date; its cause remains unknown. Do not substitute
newer refs or require an existing local object database as the normal
acquisition path. These checks confirm availability at the check date, not a
permanent remote-availability guarantee.

The [receive-memory and cancellation proposal](proposals/http-receive-memory-and-cancellation.md)
remains separate future work and adds no runtime behavior here. The current
upstream `max_response_body_bytes` accepted-body budget already exists; it must
not be reimplemented or described as a hard retained receive-memory guarantee.
Nonblocking targeted cancellation is also a separate API task. Preserve existing
client defaults, native retries, group accounting and rate limiting.
