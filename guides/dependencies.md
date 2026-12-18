# Dependencies

`kurlyk` is header-only but requires linked libraries for transport and crypto.

| Dependency | Role | Fallback |
|---|---|---|
| libcurl | HTTP client and its selected TLS backend | `-DKURLYK_USE_FALLBACK_CURL=ON` |
| OpenSSL | WebSocket TLS and OAuth PKCE | `-DKURLYK_USE_FALLBACK_OPENSSL=ON` |
| Asio (Boost or standalone) | WebSocket and listener I/O | `-DKURLYK_USE_FALLBACK_ASIO=ON` for standalone |
| Simple-WebSocket-Server | WebSocket protocol layer | `-DKURLYK_USE_FALLBACK_SIMPLE_WS_SERVER=ON` |
| Simple-Web-Server | Local test fixtures and optional bounded HTTP listener | `simple_web_server`, local source or pinned download |
| nlohmann/json | Optional JSON support behind `KURLYK_JSON_SUPPORT` | None (disabled by default) |
| Emscripten | Alternative transport for web builds | Enabled automatically when compiling for Emscripten |

On macOS, use system or Homebrew `curl` and `openssl@3`; the Windows binary
fallbacks for libcurl and OpenSSL are not used on Apple platforms. Asio and
Simple-WebSocket-Server can use the checked-out headers in `external/`.

## Pinned sources

| Dependency | Checkout or snapshot |
|---|---|
| [Windows x64 shared curl 8.24.0](../docs/mingw-curl-fallback.md) | `6b3207decfb4a7b04b086ab47eb186e6784edf0c` |
| Windows x64 OpenSSL 3.5.8 | `d7528b3ade4da0ab445c8bdb34b65907595d27f5` |
| Standalone Asio submodule | `03cf5f86a780dd102f1cdd3a59d1244d12143e46` |
| Standalone Asio remote fallback | `ed6aa8a13d51dfc6c00ae453fc9fb7df5d6ea963` |
| LimiNode Simple-WebSocket-Server submodule and fallback | `de7cb7c39edd6b4178adcc3f5f17d219720b3cdb` |
| LimiNode Simple-Web-Server submodule and fallback | `eff07fe0231add191e8433af38775153b958e426` |
| nlohmann/json submodule | `b1bb9fce0c9ae9db5cecf8e3bd78519ac70683ee` |

These are Kurlyk's defaults when the corresponding provider is selected.
Parent targets and system packages can have their own versions. Evaluate
custom HTTP providers against the [listener framing requirements](../docs/http-server.md#backend-framing-requirement).

## Policy

- Reuse parent targets first. The client looks up curl, OpenSSL and Asio
  packages before their fallbacks. For reproducible WebSocket builds,
  `KURLYK_USE_BUNDLED_SIMPLE_WS_SERVER=ON` prefers the checked-out downstream
  fork before package discovery.
- Do not edit vendored code under `external/` unless the task is an explicit
  dependency update.
- Optional features stay behind compile definitions:
  `KURLYK_JSON_SUPPORT`, `KURLYK_WEBSOCKET_SUPPORT`.

## Flat parent-provided dependencies

Kurlyk reuses existing `CURL::libcurl`, `OpenSSL::SSL`, `OpenSSL::Crypto`,
`asio::asio` (or `Boost::boost`) and `simple_ws_server` targets before selecting
its own providers. Examples also reuse `nlohmann_json::nlohmann_json` when supplied.
The listener and integration tests reuse `simple_web_server` before inspecting
any source directory.
Alternatively, set `KURLYK_SIMPLE_WEB_SERVER_SOURCE_DIR` to a local checkout
containing `server_http.hpp`. Nested Kurlyk submodules need not be initialized
when the parent provides the used dependencies.

Set `KURLYK_ALLOW_DOWNLOADS=OFF` for an offline configure. Missing dependencies
then fail with an actionable error instead of downloading. The default `ON`
preserves standalone fallback behavior. The [HTTP provider loader](../cmake/deps/fallbacks/load_simple_web_server.cmake)
uses the Simple-Web-Server commit listed above.
Offline mode does not acquire or initialize dependencies: provide their targets,
installed packages, or local checkouts beforehand.

The installed package also reuses existing dependency targets. Its default SWS
header layout is `simple-websocket-server/client_ws.hpp`. A parent-provided
`simple_ws_server` with a direct include directory containing `client_ws.hpp`
is detected as flat. For a flat include path hidden behind generator expressions
or transitive targets, propagate `KURLYK_SIMPLE_WS_CLIENT_USE_FLAT` from that target.

The [optional listener](../docs/http-server.md) has its own `kurlyk::http_server`
target and `http_server` package component. It accepts a flat parent provider
through transitive targets and `BUILD_INTERFACE` paths. The selected Asio mode
must agree with the parent. A listener-only installed consumer needs neither
curl nor OpenSSL.
