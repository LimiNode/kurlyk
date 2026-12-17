#pragma once
#ifndef KURLYK_HEADER_TESTS_INTEGRATION_HTTP_CANCELLATION_FIXTURE_HPP_INCLUDED
#define KURLYK_HEADER_TESTS_INTEGRATION_HTTP_CANCELLATION_FIXTURE_HPP_INCLUDED

#include <kurlyk.hpp>
#include <server_http.hpp>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

namespace cancellation_test {

using kurlyk::utils::ClientError;
using kurlyk::utils::make_error_code;

/// \brief Checks expectations in Debug and Release builds.
inline void require(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

/// \brief Captures completions for one request while kurlyk is pumped manually.
struct RequestResult {
    int calls = 0;
    bool ready = false;
    long status = 0;
    std::error_code error;

    /// \brief Records the status and native error of the callback.
    void capture(kurlyk::HttpResponsePtr response) {
        ++calls;
        if (response) {
            ready = response->ready;
            status = response->status_code;
            error = response->error_code;
        }
    }

    /// \brief Describes the observed callbacks, HTTP status and native error.
    std::string describe() const {
        return "calls=" + std::to_string(calls) + ", ready=" + std::to_string(ready) +
               ", status=" + std::to_string(status) + ", error=" + error.category().name() +
               ':' + std::to_string(error.value());
    }

    /// \brief Verifies there was exactly one final callback with the expected status.
    void require_final(long expected_status, const std::error_code& expected_error, const std::string& path) const {
        require(calls == 1 && ready && status == expected_status && error == expected_error,
                path + ": expected one final callback with status " + std::to_string(expected_status) +
                ", error=" + expected_error.category().name() + ':' + std::to_string(expected_error.value()) +
                ", got " + describe());
    }
};

/// \brief Holds each loopback response after receiving the HTTP request.
class LoopbackHttpFixture {
public:
    /// \brief Binds an ephemeral port and processes server handlers on the test thread.
    LoopbackHttpFixture() {
        m_server.config.address = "127.0.0.1";
        m_server.config.port = 0;
        m_server.io_service = std::make_shared<SimpleWeb::io_context>();
        m_server.default_resource["GET"] = [this](std::shared_ptr<HttpServer::Response> response,
                                                  std::shared_ptr<HttpServer::Request> request) {
            const auto inserted = m_held.emplace(request->path, std::move(response));
            require(inserted.second, "Duplicate HTTP request reached the fixture: " + request->path);
        };
        m_server.start([this](unsigned short port) {
            m_origin = "http://127.0.0.1:" + std::to_string(port);
        });
        m_server.io_service->poll();
        require(!m_origin.empty(), "Loopback HTTP server did not start");
    }

    /// \brief Returns the ephemeral origin for client-level tests.
    const std::string& origin() const { return m_origin; }

    /// \brief Makes a direct request for this fixture's endpoint.
    std::unique_ptr<kurlyk::HttpRequest> make_request(
            std::uint64_t request_id, std::uint64_t group_id, const std::string& path,
            const kurlyk::HttpRateLimitHandlePtr& limit = {}) const {
        std::unique_ptr<kurlyk::HttpRequest> request(new kurlyk::HttpRequest());
        request->request_id = request_id;
        request->group_id = group_id;
        request->method = "GET";
        request->set_url(m_origin, path);
        request->specific_rate_limit = limit;
        return request;
    }

    /// \brief Polls both manual event loops until an observable event occurs.
    template <class Predicate>
    void wait_for(Predicate ready, const std::string& description) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!ready()) {
            if (std::chrono::steady_clock::now() >= deadline) {
                require(false, "Timed out waiting for " + description);
            }
            kurlyk::process();
            m_server.io_service->poll();
            std::this_thread::yield();
        }
    }

    /// \brief Confirms that the peer has received the named request and withheld its response.
    void wait_for_request(const std::string& path, const RequestResult& result) {
        wait_for([this, &path, &result]() { return has_held_request(path) || result.calls != 0; },
                 "HTTP request " + path);
        require(result.calls == 0, path + ": callback arrived before the server released a response: " +
                                   result.describe());
    }

    /// \brief Reports whether the fixture is holding a response for this path.
    bool has_held_request(const std::string& path) const {
        return m_held.count(path) != 0;
    }

    /// \brief Releases one response as an ordinary HTTP success.
    void respond_ok(const std::string& path) {
        const auto it = m_held.find(path);
        require(it != m_held.end(), "Cannot release an unreceived HTTP request: " + path);
        *it->second << "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok";
        m_held.erase(it);
    }

private:
    using HttpServer = SimpleWeb::Server<SimpleWeb::HTTP>;
    HttpServer m_server;
    std::map<std::string, std::shared_ptr<HttpServer::Response>> m_held;
    std::string m_origin;
};

} // namespace cancellation_test

#endif // KURLYK_HEADER_TESTS_INTEGRATION_HTTP_CANCELLATION_FIXTURE_HPP_INCLUDED
