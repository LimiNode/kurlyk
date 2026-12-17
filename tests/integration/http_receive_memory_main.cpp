#define KURLYK_AUTO_INIT 0
#include <kurlyk.hpp>
#include <server_http.hpp>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using HttpServer = SimpleWeb::Server<SimpleWeb::HTTP>;
using Response = std::shared_ptr<HttpServer::Response>;
using Request = std::shared_ptr<HttpServer::Request>;
using kurlyk::utils::ClientError;
using kurlyk::utils::make_error_code;

const std::chrono::seconds timeout(10);
const std::size_t generous = 1024 * 1024;

/// \brief Keeps checks enabled in Release builds.
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << std::endl;
        std::exit(1);
    }
}

/// \brief Verifies accounting is idle between independent scenarios.
void configure(std::size_t bytes) {
    require(!kurlyk::receive_memory_bytes(), "A finished transfer still owns receive storage");
    require(kurlyk::set_max_total_receive_memory_bytes(bytes), "Idle budget update failed");
    require(kurlyk::max_total_receive_memory_bytes() == bytes, "Wrong aggregate budget");
    require(!kurlyk::peak_receive_memory_bytes(), "Budget update did not reset the peak");
}

/// \brief Exercises arithmetic and deterministic fragmentation without relying on TCP boundaries.
void check_storage() {
    using kurlyk::detail::HttpReceiveStorage;
    const std::size_t maximum = (std::numeric_limits<std::size_t>::max)();
    kurlyk::HttpRequest config;
    require(!config.max_receive_memory_bytes, "Request memory limit should be opt-in");
    config.set_max_receive_memory_bytes(maximum);
    require(config.max_receive_memory_bytes == maximum, "Request memory setter narrowed its input");
    configure(0);
    {
        HttpReceiveStorage unmetered(0);
        require(!unmetered.enabled(), "Unlimited request took the metered path");
        require(!kurlyk::set_max_total_receive_memory_bytes(1), "Changed policy during unlimited attempt");
    }
    {
        HttpReceiveStorage storage(maximum);
        const char line[] = "X: value\r\n";
        auto fields = kurlyk::utils::detail::split_http_header_pair(line, sizeof(line) - 1);
        require(!storage.append_body("x", maximum), "Body charge overflow was accepted");
        fields.value_size = maximum;
        require(!storage.append_header(line, fields), "Header length overflow was accepted");
        require(!kurlyk::receive_memory_bytes(), "Overflow consumed a charge");
        require(storage.append_body("x", 1), "Could not start a fragmented body");
        const std::size_t first = kurlyk::receive_memory_bytes();
        require(first > sizeof(kurlyk::HttpResponse) + 2, "First fragment has no delivery allowance");
        require(storage.append_body("x", 1), "Could not continue a fragmented body");
        const std::size_t growth = kurlyk::receive_memory_bytes() - first;
        require(growth >= 2 + 2 * sizeof(std::size_t) + 2 * sizeof(void*), "Uncharged block metadata");
        for (int i = 2; i < 8192; ++i) {
            require(storage.append_body("x", 1), "Fragmented append failed");
        }
        require(kurlyk::receive_memory_bytes() == first + growth * 8191, "Fragment charges were lost");
        kurlyk::HttpResponse output;
        require(storage.deliver(output) && output.content == std::string(8192, 'x'), "Fragmented body lost data");
        storage.release();
        storage.release();
        require(!kurlyk::receive_memory_bytes(), "Repeated release changed the balance");
    }
    {
        kurlyk::detail::HttpReceiveBudget budget;
        budget.begin();
        require(budget.acquire(maximum) && !budget.acquire(1), "Aggregate accounting wrapped");
        budget.end(maximum);
        require(!budget.used() && budget.peak() == maximum, "Aggregate peak wrapped");
    }
    char header[] = "X: a\r\n";
    kurlyk::Headers headers;
    require(!kurlyk::HttpRequestHandler::parse_http_response_header(header, maximum, 2, &headers),
            "Header callback accepted an overflowing byte count");
    require(headers.empty(), "Overflowing header reached output");
    std::string key = "X: " + std::string(64, 'k') + "\r\n";
    std::string value;
    kurlyk::utils::parse_http_header_pair(key.data(), key.size(), key, value);
    require(key == "X" && value == std::string(64, 'k'), "Header parser invalidated aliased input");
}

/// \brief Gates a one-byte suffix until the client has processed the prefix.
class HeldTransfer {
public:
    void start(Response response) {
        std::shared_future<void> gate;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_release.reset(new std::promise<void>());
            gate = m_release->get_future().share();
        }
        response->close_connection_after_response = true;
        *response << "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\na";
        response->send([response, gate](const SimpleWeb::error_code& error) {
            require(!error, "Loopback server could not send prefix");
            require(gate.wait_for(timeout) == std::future_status::ready, "Suffix gate timed out");
            *response << "b";
        });
    }

    void release() {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_release->set_value();
        m_release.reset();
    }

private:
    std::mutex m_mutex;
    std::unique_ptr<std::promise<void>> m_release;
};

/// \brief Serves exact-size, redirected, compressed, fragmented and retryable responses.
void add_routes(HttpServer& server, HeldTransfer& held, std::atomic<int>& retries) {
    server.resource["^/one$"]["GET"] = [](Response response, Request) {
        response->close_connection_after_response = true;
        *response << "HTTP/1.1 200 OK\r\nContent-Length: 1\r\nConnection: close\r\n\r\na";
    };
    server.resource["^/hold$"]["GET"] = [&held](Response response, Request) { held.start(response); };
    server.resource["^/retry$"]["GET"] = [&retries](Response response, Request) {
        response->close_connection_after_response = true;
        *response << (++retries == 1 ? "HTTP/1.1 503 Busy" : "HTTP/1.1 200 OK")
                  << "\r\nContent-Length: 1\r\nConnection: close\r\n\r\na";
    };
    server.resource["^/redirect$"]["GET"] = [](Response response, Request) {
        response->close_connection_after_response = true;
        *response << "HTTP/1.1 302 Found\r\nLocation: /one\r\nX-First: yes\r\n"
                     "Content-Length: 0\r\nConnection: close\r\n\r\n";
    };
    server.resource["^/headers$"]["GET"] = [](Response response, Request) {
        response->close_connection_after_response = true;
        *response << "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n";
        for (int i = 0; i < 64; ++i) *response << "X-Dup: " << i << "\r\n";
        *response << "\r\n";
    };
    server.resource["^/chunked$"]["GET"] = [](Response response, Request) {
        response->close_connection_after_response = true;
        *response << "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
                  << "800\r\n" << std::string(2048, 'g') << "\r\n800\r\n"
                  << std::string(2048, 'g') << "\r\n0\r\n\r\n";
    };
    server.resource["^/close$"]["GET"] = [](Response response, Request) {
        response->close_connection_after_response = true;
        *response << "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n" << std::string(4096, 'g');
    };
    server.resource["^/gzip$"]["GET"] = [](Response response, Request) {
        // Fixed gzip member for 4096 copies of 'g'. No compression dependency in the test.
        static const char compressed[] =
            "\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\x0a\xed\xc1\x01\x0d\x00\x00"
            "\x00\xc2\xa0\xb8\xef\xdf\xc0\x1e\x0e\x28\x00\x00\x00\xe0\xdd\x00"
            "\x02\x8e\x96\xfd\x00\x10\x00\x00";
        response->close_connection_after_response = true;
        *response << "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: "
                  << sizeof(compressed) - 1 << "\r\nConnection: close\r\n\r\n"
                  << std::string(compressed, sizeof(compressed) - 1);
    };
}

/// \brief Waits for publication through the future API.
kurlyk::HttpResponsePtr fetch(kurlyk::HttpClient& client, const std::string& path) {
    auto future = client.get(path, kurlyk::QueryParams(), kurlyk::Headers());
    require(future.wait_for(timeout) == std::future_status::ready, "HTTP future timed out");
    auto result = future.get();
    require(result && result->ready, "Missing final future response");
    return result;
}

/// \brief Rejects successful truncation, automatic retries and accidental payload delivery.
void expect_rejection(const kurlyk::HttpResponse& response) {
    require(response.error_code == make_error_code(ClientError::ReceiveMemoryLimitExceeded),
            "Missing receive memory error");
    require(!response.error_message.empty() && response.retry_attempt == 1,
            "Receive failure was retried or had no diagnostic");
    require(response.content.empty() && response.headers.empty(), "Rejected payload escaped");
}

/// \brief Retains all responses and samples charges at callback entry.
struct Capture {
    std::promise<void> first_chunk;
    std::promise<void> completed;
    std::vector<kurlyk::HttpResponsePtr> chunks;
    std::vector<kurlyk::HttpResponsePtr> attempts;
    kurlyk::HttpResponsePtr final;
    std::size_t final_charge = 0;

    void start(kurlyk::HttpClient& client, const char* path) {
        require(client.get(path, kurlyk::QueryParams(), kurlyk::Headers(),
                [this](kurlyk::HttpResponsePtr response) {
            require(static_cast<bool>(response), "Null callback response");
            const auto used = kurlyk::receive_memory_bytes();
            if (response->stream_chunk) {
                require(!response->ready && used, "Streaming callback lost active charge");
                chunks.push_back(std::move(response));
                if (chunks.size() == 1) first_chunk.set_value();
            } else if (response->ready) {
                require(!final, "Multiple final callbacks");
                final_charge = used;
                final = std::move(response);
                completed.set_value();
            } else {
                require(!used, "Previous attempt retained a charge during retry callback");
                attempts.push_back(std::move(response));
            }
        }), "Request admission failed");
    }

    void wait_for_chunk() {
        require(first_chunk.get_future().wait_for(timeout) == std::future_status::ready,
                "Prefix callback timed out");
    }

    void finish(kurlyk::HttpClient& client) {
        require(completed.get_future().wait_for(timeout) == std::future_status::ready,
                "Final callback timed out");
        require(client.wait_requests_for(timeout), "Group accounting did not settle");
        require(!final_charge && !kurlyk::receive_memory_bytes(), "Final callback retained a charge");
    }
};

/// \brief Derives a portable one-byte boundary and checks both caps with retained outputs.
std::size_t check_boundaries(kurlyk::HttpClient& client) {
    configure(0);
    auto unlimited = fetch(client, "/one");
    require(!unlimited->error_code && !kurlyk::peak_receive_memory_bytes(), "Unlimited path was metered");
    client.set_max_receive_memory_bytes(generous);
    auto sample = fetch(client, "/one");
    const auto exact = kurlyk::peak_receive_memory_bytes();
    require(!sample->error_code && exact > sizeof(kurlyk::HttpResponse), "No one-byte response charge");
    configure(0);
    client.set_max_receive_memory_bytes(exact - 1);
    expect_rejection(*fetch(client, "/one"));
    require(kurlyk::peak_receive_memory_bytes() < exact, "Allocation exceeded the per-attempt limit");
    client.set_max_receive_memory_bytes(exact);
    auto retained = fetch(client, "/one");
    require(!retained->error_code && retained->content == "a", "Exact request budget rejected");
    configure(exact - 1);
    client.set_max_receive_memory_bytes(0);
    expect_rejection(*fetch(client, "/one"));
    require(kurlyk::peak_receive_memory_bytes() < exact, "Allocation exceeded the aggregate limit");
    configure(exact);
    auto next = fetch(client, "/one");
    require(!next->error_code && next->content == "a" && retained->content == "a",
            "A retained response consumed another attempt's budget");
    require(kurlyk::peak_receive_memory_bytes() == exact, "Inconsistent aggregate peak");
    std::cout << "One-byte body plus two headers charged " << exact << " bytes\n";
    return exact;
}

/// \brief Checks retained redirects, header-only growth and decoded body accounting.
void check_formats(kurlyk::HttpClient& client, std::size_t exact) {
    configure(0);
    client.set_max_receive_memory_bytes(generous);
    auto redirect = fetch(client, "/redirect");
    require(!redirect->error_code && redirect->content == "a" && redirect->headers.count("X-First") == 1,
            "Redirect lost its first response headers");
    client.set_max_receive_memory_bytes(exact);
    expect_rejection(*fetch(client, "/redirect"));
    client.set_max_receive_memory_bytes(generous);
    auto duplicates = fetch(client, "/headers");
    require(!duplicates->error_code && duplicates->headers.count("X-Dup") == 64,
            "Duplicate headers were discarded");
    client.set_max_receive_memory_bytes(4096);
    expect_rejection(*fetch(client, "/headers"));
    const bool gzip = curl_version_info(CURLVERSION_NOW)->features & CURL_VERSION_LIBZ;
    if (gzip) client.set_accept_encoding(false, false, true);
    for (const std::string path : {"/chunked", "/close", "/gzip"}) {
        if (path == "/gzip" && !gzip) {
            std::cout << "Skipping gzip because this libcurl lacks zlib\n";
            continue;
        }
        client.set_max_receive_memory_bytes(generous);
        auto result = fetch(client, path);
        require(!result->error_code && result->content == std::string(4096, 'g'), "Invalid decoded body");
        client.set_max_receive_memory_bytes(4096);
        expect_rejection(*fetch(client, path));
    }
    configure(0);
}

/// \brief Verifies handoff of retained chunks, body-limit precedence and retry cleanup.
void check_streams(kurlyk::HttpClient& client, HeldTransfer& held, std::size_t exact) {
    configure(generous);
    client.set_max_receive_memory_bytes(0);
    client.set_streaming(true);
    Capture accepted;
    accepted.start(client, "/hold");
    accepted.wait_for_chunk();
    held.release();
    accepted.finish(client);
    require(!accepted.final->error_code && accepted.final->content == "ab" &&
            accepted.chunks.size() == 2 && accepted.chunks[0]->content == "a" &&
            accepted.chunks[1]->content == "b", "Successful streaming did not preserve both chunks");

    configure(exact);
    Capture limited;
    limited.start(client, "/hold");
    limited.wait_for_chunk();
    held.release();
    limited.finish(client);
    expect_rejection(*limited.final);
    require(limited.chunks.size() == 1 && limited.chunks[0]->content == "a" &&
            limited.chunks[0]->headers.count("Content-Length") && limited.attempts.empty(),
            "Rejected chunk was delivered or retried");

    client.set_max_response_body_bytes(1);
    Capture body;
    body.start(client, "/hold");
    body.wait_for_chunk();
    held.release();
    body.finish(client);
    require(body.final->error_code == make_error_code(ClientError::ResponseTooLarge) &&
            body.final->content == "a" && body.chunks.size() == 1, "Body-limit precedence changed");
    client.set_max_response_body_bytes(0);
    client.set_streaming(false);
    Capture retry;
    retry.start(client, "/retry");
    retry.finish(client);
    require(retry.attempts.size() == 1 && retry.attempts[0]->status_code == 503 &&
            retry.attempts[0]->content == "a" && !retry.final->error_code && retry.final->content == "a",
            "Retry leaked storage or discarded its retained response");
    require(limited.chunks[0]->content == "a", "Retained stream data changed");
}

/// \brief Forces two simultaneous transfers and verifies release before cancellation publication.
void check_concurrent(kurlyk::HttpClient& client, const std::string& host,
                      HeldTransfer& held, std::size_t exact) {
    kurlyk::HttpClient peer(host);
    peer.set_retry_attempts(3, 0);
    client.set_streaming(true);
    for (std::size_t requests = 1; requests <= 2; ++requests) {
        configure(exact * requests);
        Capture active;
        active.start(client, "/hold");
        active.wait_for_chunk();
        require(kurlyk::receive_memory_bytes() == exact, "Unexpected active receive charge");
        require(!kurlyk::set_max_total_receive_memory_bytes(0), "Active budget was changed");
        require(kurlyk::max_total_receive_memory_bytes() == exact * requests, "Rejected setter changed limit");
        auto second = fetch(peer, "/one");
        if (requests == 1) expect_rejection(*second);
        else require(!second->error_code && second->content == "a", "Second exact transfer failed");
        require(kurlyk::receive_memory_bytes() == exact, "Peer completion released the active transfer");
        require(kurlyk::peak_receive_memory_bytes() == exact * requests, "Incorrect aggregate high-water mark");
        client.cancel_requests();
        active.finish(client);
        held.release();
        require(active.final->error_code == make_error_code(ClientError::CancelledByUser) &&
                active.final->content == "a" && active.attempts.empty(), "Cancellation lost its prefix");
        require(!fetch(peer, "/one")->error_code, "No recovery after cancellation");
    }
    configure(0);
}

/// \brief Stops the engine while a charged response is still in flight.
void check_shutdown(kurlyk::HttpClient& client, HeldTransfer& held, std::size_t exact) {
    configure(exact);
    client.set_streaming(true);
    Capture active;
    active.start(client, "/hold");
    active.wait_for_chunk();
    kurlyk::deinit();
    held.release();
    active.finish(client);
    require(active.final->error_code == make_error_code(ClientError::AbortedDuringDestruction) &&
            active.final->content == "a" && active.attempts.empty(), "Shutdown lost the active prefix");
}

} // namespace

int main() {
    check_storage();
    HttpServer server;
    server.config.address = "127.0.0.1";
    server.config.port = 0;
    server.config.thread_pool_size = 3;
    HeldTransfer held;
    std::atomic<int> retries(0);
    add_routes(server, held, retries);
    std::promise<unsigned short> started;
    std::thread thread([&server, &started]() {
        server.start([&started](unsigned short port) { started.set_value(port); });
    });
    auto port = started.get_future();
    require(port.wait_for(timeout) == std::future_status::ready, "Loopback server startup timed out");
    const std::string host = "http://127.0.0.1:" + std::to_string(port.get());
    kurlyk::init(true);
    {
        kurlyk::HttpClient client(host);
        client.set_retry_attempts(3, 0);
        client.set_max_in_flight(1);
        client.set_rate_limit(1000, 1000, kurlyk::RateLimitType::RL_GENERAL, true);
        const auto exact = check_boundaries(client);
        check_formats(client, exact);
        check_streams(client, held, exact);
        check_concurrent(client, host, held, exact);
        check_shutdown(client, held, exact);
    }
    configure(0);
    server.stop();
    thread.join();
    std::cout << "HTTP receive memory integration test passed" << std::endl;
}
