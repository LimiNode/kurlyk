# Build and Test

## Dependencies

- **libcurl** — HTTP transport
- **OpenSSL** — WebSocket TLS and OAuth PKCE. The HTTP client uses libcurl's TLS backend.
- **Boost.Asio** or **standalone Asio** — WebSocket and optional listener I/O
- **Simple-WebSocket-Server** — WebSocket protocol layer
- **Simple-Web-Server** — optional [HTTP listener](../docs/http-server.md) and local integration fixtures

Header-only dependencies such as Asio and Simple-WebSocket-Server are bundled
as git submodules under `external/`. libcurl and OpenSSL can be provided by the
system or fetched through the platform-specific fallback snapshot repositories.

## Quick Build

Add `include/` to your compiler's include path and link against the libraries above. Examples live in `examples/`.

Build all repository targets with CMake:

```bash
cmake -S . -B build-examples -DKURLYK_BUILD_EXAMPLES=ON
cmake --build build-examples --config Release
```

For MinGW, select the generator and compilers explicitly:

```bash
cmake -S . -B build-examples-mingw -G "MinGW Makefiles" \
    -DCMAKE_C_COMPILER=gcc \
    -DCMAKE_CXX_COMPILER=g++ \
    -DKURLYK_BUILD_EXAMPLES=ON
cmake --build build-examples-mingw --config Release
```

### Minimal manual compilation (HTTP only)

```bash
g++ examples/simple_http_request_example.cpp -Iinclude -std=c++17 \
    -pthread -lcurl -lssl -lcrypto -DKURLYK_WEBSOCKET_SUPPORT=0 -o simple_http_example
./simple_http_example
```

## Fallback Dependencies

CMake can automatically download missing dependencies. Availability depends on the compiler and linkage type.

| Dependency | MinGW (Shared) | MinGW (Static) | MSVC (Shared) | MSVC (Static) | macOS (system/Homebrew) |
|------------|---------------|---------------|---------------|---------------|-------------------------|
| OpenSSL    | yes           | no            | yes           | yes           | yes                     |
| curl       | yes           | no            | yes           | no            | yes                     |

Asio and Simple-WebSocket-Server are header-only and work for all build variants.

Both x64 Windows toolchains use the same pinned curl-for-win snapshot
built with LLVM-MinGW. `libcurl.dll.a` is the import library for
`libcurl-x64.dll`. The fallback requires shared mode and enabled downloads.
For static linking or an offline build, supply `CURL::libcurl` or an
installed package discoverable by `find_package(CURL)`. Deploy the DLL
beside the executable or add its directory to `PATH` at runtime.
See the [Windows qualification guide](../docs/mingw-curl-fallback.md) for
header isolation, the runtime DLL checksum and offline consumer tests.

An existing `simple_web_server` target keeps precedence over local/remote
sources, but its transitive usage requirements are validated first. The
integration loader requires an include root exposing `server_http.hpp`.
Standalone mode requires effective `ASIO_STANDALONE` and forbids Boost target
dependencies; Boost mode forbids `ASIO_STANDALONE`. Plain target dependencies,
aliases and build-interface include paths are supported. Unevaluated dependency
generator expressions fail closed rather than silently selecting a backend.

The local configuration fixtures run offline with the default CMake generator.
Use `-DCMAKE_GENERATOR="MinGW Makefiles" -DCMAKE_CXX_COMPILER=g++` before `-P`
to select MinGW on Windows.

```bash
cmake -DKURLYK_SOURCE_DIR="$PWD" -DKURLYK_TEST_BUILD_DIR="$PWD/build/provider-contracts" -P tests/flat/check_provider_contracts.cmake
```

### CMake fallback options

| Option | Description |
|--------|-------------|
| `KURLYK_USE_FALLBACK_OPENSSL` | Enables OpenSSL fallback. |
| `KURLYK_USE_FALLBACK_CURL` | Enables libcurl fallback. |
| `KURLYK_USE_FALLBACK_ASIO` | Enables Asio fallback. |
| `KURLYK_USE_FALLBACK_SIMPLE_WS_SERVER` | Enables Simple-WebSocket-Server fallback. |
| `KURLYK_OPENSSL_SHARED` | Loads OpenSSL as a shared library when fallback is enabled. |
| `KURLYK_CURL_SHARED` | Loads libcurl as a shared library when fallback is enabled. |
| `KURLYK_BUILD_EXAMPLES` | Builds all targets from the `examples/` directory. |
| `KURLYK_ALLOW_DOWNLOADS` | Allows pinned remote fallbacks (default `ON`); set `OFF` for fail-closed offline configuration. |
| `KURLYK_SIMPLE_WEB_SERVER_SOURCE_DIR` | Uses a local HTTP-server checkout when no `simple_web_server` target exists. |
| `KURLYK_HTTP_SERVER_SUPPORT` | Enables the separate `kurlyk::http_server` target and installed listener component. Defaults to `OFF`. |

## Testing

The repository includes auth unit tests, integration tests, ODR checks, and portable smoke checks. When modifying library headers, compile at least one example from `examples/` (e.g., `simple_http_request_example.cpp`) to ensure the code still builds.

### Native HTTP regression suite

With local submodules, curl and OpenSSL available, run the integration
suite without dependency downloads. Configure separate build directories
for C++11/Debug and C++17/Release.

```bash
cmake -S tests/integration -B build-http-11 -DCMAKE_CXX_STANDARD=11 \
    -DCMAKE_CXX_STANDARD_REQUIRED=ON -DCMAKE_CXX_EXTENSIONS=OFF \
    -DCMAKE_BUILD_TYPE=Debug -DKURLYK_ALLOW_DOWNLOADS=OFF \
    -DKURLYK_USE_FALLBACK_ASIO=ON -DKURLYK_USE_FALLBACK_SIMPLE_WS_SERVER=ON
cmake --build build-http-11
ctest --test-dir build-http-11 --no-tests=error --output-on-failure --timeout 120
```

The processing, cancellation, future, streaming, body and receive budget
regressions support C++11. Some older integration targets explicitly
request C++17. MSVC uses its earliest available language mode for a C++11
minimum. Inspect the generated compile options when reporting coverage.
CTest clears proxy environment variables for the child processes.
The [offline example](../examples/cancel_http_requests.cpp) exercises
pre-dispatch cancellation and both budgets without opening a connection.

### Windows integration suite

The PowerShell runner configures both MinGW and MSVC profiles, builds Release
targets and runs each registered test through CTest. This includes the controlled
proxy routes, per-test deadlines and isolation of inherited proxy variables.
Any failed configuration, build or test makes the script exit unsuccessfully.

```powershell
powershell -ExecutionPolicy Bypass -File tests/integration/run_integration_tests.ps1
```

### macOS integration suite

```bash
brew install ninja curl openssl@3
OSSL="$(brew --prefix openssl@3)"
CURL="$(brew --prefix curl)"
PATH="$CURL/bin:$PATH" cmake -S tests/integration -B build-macos -G Ninja \
    -DCMAKE_CXX_STANDARD=17 -DCMAKE_CXX_STANDARD_REQUIRED=ON \
    -DOPENSSL_ROOT_DIR="$OSSL" -DCMAKE_PREFIX_PATH="$OSSL;$CURL" \
    -DKURLYK_USE_FALLBACK_ASIO=ON \
    -DKURLYK_USE_FALLBACK_SIMPLE_WS_SERVER=ON
cmake --build build-macos
ctest --test-dir build-macos --output-on-failure
```

### ODR suite

```powershell
powershell -ExecutionPolicy Bypass -File tests/odr/run_odr_tests.ps1
```

### Portable smoke test

```bash
c++ tests/smoke/header_smoke.cpp -Iinclude -std=c++11 -o header_smoke
./header_smoke

c++ tests/smoke/header_smoke.cpp -Iinclude -std=c++17 -o header_smoke
./header_smoke

c++ tests/smoke/http_header_smoke.cpp -Iinclude -std=c++11 -o http_header_smoke
./http_header_smoke

c++ tests/smoke/proxy_config_smoke.cpp -Iinclude -std=c++11 -o proxy_config_smoke
./proxy_config_smoke

cmake -S tests/smoke -B build-full-cpp11-smoke -G Ninja \
    -DCMAKE_CXX_STANDARD=11 -DCMAKE_CXX_STANDARD_REQUIRED=ON \
    -DKURLYK_USE_STANDALONE_ASIO=ON \
    -DKURLYK_USE_FALLBACK_ASIO=ON \
    -DKURLYK_USE_FALLBACK_SIMPLE_WS_SERVER=ON
cmake --build build-full-cpp11-smoke
```

## CI Coverage

| Platform | Coverage |
|----------|----------|
| Windows | MinGW and MSVC integration builds, pinned curl DLL and OpenSSL header checks, offline and installed consumers, HTTP and WebSocket integration. |
| Windows extras | ODR checks for singleton and auto-initialization headers. |
| Linux | C++11/C++17 header smoke, HTTP/WebSocket compile checks, examples, full integration suite, Auth and OAuth, installed and offline consumers, remote dependency fallbacks and focused Clang ASan/UBSan tests. |
| macOS | C++11/C++17 header smoke, C++11 HTTP/proxy checks, full C++11 HTTP/WebSocket compile-only smoke, and C++17 integration tests. |
| Optional HTTP listener | C++11/C++17 Debug and Release loopback tests on Linux, Windows and macOS. Installed components, incompatible provider rejection, ASan and UBSan on Linux. |

## Documentation

Use Doxygen 1.11.0 to build and verify the HTML reference from the repository root.

```bash
git submodule update --init -- .github/doxygen-awesome-css
cmake -P cmake/build_docs.cmake
```

The script reads the Kurlyk version from `project()` in `CMakeLists.txt` and
checks the generated project header in `build/docs/html/index.html`. To verify
a release tag locally, pass it before `-P`, for example
`cmake "-DKURLYK_RELEASE_TAG=v1.2.1" -P cmake/build_docs.cmake`.

The [documentation workflow](../.github/workflows/publish.yaml) verifies
pull requests, version tags and published releases. Only a push to `main`
or a manual run on `main` can update the [published documentation](https://liminode.github.io/kurlyk/).
