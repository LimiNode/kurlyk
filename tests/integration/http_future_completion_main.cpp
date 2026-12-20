#define KURLYK_AUTO_INIT 0
#include <kurlyk.hpp>
#include <server_http.hpp>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <future>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <utility>

namespace {

using HttpServer = SimpleWeb::Server<SimpleWeb::HTTP>;
using kurlyk::HttpClient;
using kurlyk::HttpResponsePtr;
using kurlyk::utils::ClientError;
using namespace std::chrono;

const seconds deadline(10);
const milliseconds no_wait(0);

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << std::endl;
        std::exit(1);
    }
}

template <typename Future>
bool ready(Future& future) {
    return future.wait_for(no_wait) == std::future_status::ready;
}

template <typename Future>
void await(Future& future, bool background, const char* message) {
    if (!background) {
        const auto end = steady_clock::now() + deadline;
        while (!ready(future) && steady_clock::now() < end) {
            kurlyk::process();
            future.wait_for(milliseconds(1));
        }
    }
    require(future.wait_for(background ? deadline : seconds(0)) ==
                std::future_status::ready,
            message);
}

HttpResponsePtr take(std::future<HttpResponsePtr> future, bool background) {
    await(future, background, "HTTP response future did not complete");
    auto response = future.get();
    require(response && response->ready, "HTTP future needs a final response");
    return response;
}

void check_ok(const HttpResponsePtr& response, const char* body) {
    require(response->status_code == 200 && !response->error_code &&
                response->content == body,
            "Expected a successful HTTP response with the fixture body");
}

/// \brief Verifies synchronous rejection before the processor runs.
void check_refused(std::future<HttpResponsePtr> future) {
    require(ready(future), "Over-cap refusal must be immediate");
    const auto response = future.get();
    require(response && response->ready && response->error_code ==
                kurlyk::utils::make_error_code(ClientError::QueueLimitExceeded),
            "Over-cap refusal needs a final QueueLimitExceeded response");
}

struct Gate {
    std::promise<void> entered;
    std::promise<void> release;
    std::shared_future<void> reached = entered.get_future().share();
    std::shared_future<void> opened = release.get_future().share();

    void hold() {
        entered.set_value();
        await(opened, true, "Fixture gate was not released");
    }
};

void add_held_route(HttpServer& server, const std::string& path, Gate& gate) {
    server.resource["^" + path + "$"]["GET"] = [&gate](
            std::shared_ptr<HttpServer::Response> response,
            std::shared_ptr<HttpServer::Request>) {
        gate.hold();
        *response << "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
    };
}

void check_cancelled(std::future<HttpResponsePtr> future) {
    require(ready(future), "Cancellation returned before the future was ready");
    auto response = future.get();
    require(response && response->ready && response->status_code == 499 &&
                response->error_code == kurlyk::utils::make_error_code(ClientError::CancelledByUser),
            "Cancelled request did not return its final cancellation response");
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "Specify manual or background processing");
    const bool background = std::string(argv[1]) == "background";
    require(background || std::string(argv[1]) == "manual", "Unknown processing mode");
    kurlyk::init(background);
    auto duplicate_completions = std::make_shared<std::atomic<int>>(0);
    kurlyk::core::NetworkWorker::get_instance().add_error_handler(
        [duplicate_completions](const std::exception& error, const char*, const char*, int, const char*) {
            const auto* future_error = dynamic_cast<const std::future_error*>(&error);
            if (future_error && future_error->code() == std::future_errc::promise_already_satisfied) {
                ++(*duplicate_completions);
            }
        });

    HttpServer server;
    server.config.address = "127.0.0.1";
    server.config.port = 0;
    server.config.thread_pool_size = 3;

    std::atomic<int> get_count{0};
    std::atomic<int> post_count{0};
    server.resource["^/value$"]["GET"] = [&get_count](
            std::shared_ptr<HttpServer::Response> response,
            std::shared_ptr<HttpServer::Request>) {
        ++get_count;
        *response << "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
    };
    server.resource["^/value$"]["POST"] = [&post_count](
            std::shared_ptr<HttpServer::Response> response,
            std::shared_ptr<HttpServer::Request> request) {
        ++post_count;
        require(request->content.string() == "payload", "Unexpected POST bytes");
        *response << "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
    };

    Gate peer_gate;
    Gate cancel_gate;
    Gate next_gate;
    Gate destroy_gate;
    Gate shutdown_gate;
    add_held_route(server, "/peer", peer_gate);
    add_held_route(server, "/cancel", cancel_gate);
    add_held_route(server, "/next", next_gate);
    add_held_route(server, "/destroy", destroy_gate);
    add_held_route(server, "/shutdown", shutdown_gate);

    Gate retry_gate;
    std::atomic<int> retry_hits{0};
    server.resource["^/retry$"]["GET"] = [&retry_gate, &retry_hits](
            std::shared_ptr<HttpServer::Response> response,
            std::shared_ptr<HttpServer::Request>) {
        if (++retry_hits == 2) retry_gate.hold();
        *response << "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n\r\n";
    };

    std::promise<unsigned short> port;
    auto listening = port.get_future();
    std::thread server_thread([&server, &port]() {
        server.start([&port](unsigned short value) { port.set_value(value); });
    });
    await(listening, true, "HTTP fixture did not start");
    const std::string host = "http://127.0.0.1:" + std::to_string(listening.get());

    {
        HttpClient client(host);
        client.set_max_in_flight(1);
        client.set_rate_limit(128, 60000, kurlyk::RateLimitType::RL_GENERAL, true);
        client.set_retry_attempts(1, 0);
        const int pairs = 24;
        for (int i = 0; i < pairs; ++i) {
            check_ok(take(client.get("/value", {}, {}), background), "ok");
            require(client.in_flight_requests() == 0, "Ready GET retained its admission slot");
            check_ok(take(client.post("/value", {}, {}, "payload"), background), "ok");
            require(client.in_flight_requests() == 0, "Ready POST retained its admission slot");
        }
        require(get_count.load() == pairs && post_count.load() == pairs,
                "Cap-one sequence had an unexpected physical request count");
        client.clear_rate_limit();

        client.set_max_in_flight(2);
        auto peer = client.get("/peer", {}, {});
        await(peer_gate.reached, background, "Peer request never reached the server");
        check_ok(take(client.get("/value", {}, {}), background), "ok");
        require(!ready(peer) && client.in_flight_requests() == 1,
                "The completed future must release only its own slot");
        client.set_max_in_flight(1);
        check_refused(client.get("/value", {}, {}));
        require(get_count.load() == pairs + 1, "A refused request reached the server");
        peer_gate.release.set_value();
        check_ok(take(std::move(peer), background), "ok");

        const auto limit = kurlyk::create_rate_limit(0, 60000, true);
        require(client.assign_rate_limit_handle(limit), "Could not install sequential limit");
        Gate callback_gate, submitted;
        std::future<HttpResponsePtr> nested;
        require(client.get("/value", {}, {}, [&client, &callback_gate, &submitted, &nested](HttpResponsePtr response) {
                    if (!response || !response->ready) return;
                    callback_gate.hold();
                    nested = client.get("/value", {}, {});
                    submitted.hold();
                }),
                "Ordinary callback request was refused");
        std::future<void> pump;
        if (!background) {
            auto reached = callback_gate.reached;
            pump = std::async(std::launch::async, [reached]() mutable {
                await(reached, false, "Manual callback did not run");
            });
        }
        await(callback_gate.reached, true, "Ordinary callback did not run");
        require(client.in_flight_requests() == 1 && !client.wait_requests_for(milliseconds(20)),
                "A held ordinary callback must keep the group busy");

        // A free client slot cannot override a full global queue. Refusal
        // must preserve the running callback and leave its slot available.
        const auto queue_limit = kurlyk::max_pending_requests();
        kurlyk::set_max_pending_requests(1);
        auto queued = kurlyk::http_get(host + "/value", {}, {});
        require(!ready(queued.second), "Could not occupy the global queue");
        check_refused(client.get("/value", {}, {}));
        require(client.in_flight_requests() == 1, "Queue refusal changed the callback's group");
        kurlyk::set_max_pending_requests(queue_limit);

        // The callback and the calling thread compete for the same free slot.
        // Keep the processor inside the callback until both submissions return.
        callback_gate.release.set_value();
        auto competing = client.get("/value", {}, {});
        await(submitted.reached, true, "Callback could not submit a successor");
        require(ready(nested) != ready(competing), "Exactly one successor must be admitted");
        if (ready(nested)) std::swap(nested, competing);
        check_refused(std::move(competing));
        require(!client.get("/value", {}, {}, [](HttpResponsePtr) {
                    require(false, "Rejected third request received a callback");
                }), "Third request acquired an occupied slot");
        require(client.in_flight_requests() == 2 && !client.wait_requests_for(milliseconds(20)),
                "Group must include the first callback and the admitted successor");
        require(kurlyk::HttpRequestManager::get_instance().time_until_next_allowed(limit, {}, "", "").sequential_blocked,
                "Admission release also released the sequential token");
        submitted.release.set_value();
        if (pump.valid()) pump.get();
        check_ok(take(std::move(queued.second), background), "ok");
        check_ok(take(std::move(nested), background), "ok");
        require(client.wait_requests_for(deadline) && client.in_flight_requests() == 0,
                "Group stayed busy after the callback and successor completed");
        client.clear_rate_limit();
        kurlyk::HttpRequestManager::get_instance().remove_limit(limit);

        client.set_rate_limit(8, 60000, kurlyk::RateLimitType::RL_GENERAL, true);
        client.set_retry_attempts(2, 0);
        auto retry = client.get("/retry", {}, {});
        await(retry_gate.reached, background, "Retry did not reach the server");
        require(!ready(retry) && client.in_flight_requests() == 1,
                "An intermediate retry released its future or admission slot");
        check_refused(client.get("/value", {}, {}));
        retry_gate.release.set_value();
        auto exhausted = take(std::move(retry), background);
        require(exhausted->status_code == 500 && exhausted->retry_attempt == 2 &&
                    retry_hits.load() == 2 && client.in_flight_requests() == 0,
                "Retry exhaustion did not settle the request once after two attempts");

        client.set_max_response_body_bytes(1);
        auto limited = take(client.get("/value", {}, {}), background);
        require(limited->error_code == kurlyk::utils::make_error_code(ClientError::ResponseTooLarge) &&
                    limited->retry_attempt == 1 && client.in_flight_requests() == 0,
                "Body-limit terminal did not settle without retry");
        client.set_max_response_body_bytes(0);
        check_ok(take(client.get("/value", {}, {}), background), "ok");
        client.clear_rate_limit();
    }

    auto& manager = kurlyk::HttpRequestManager::get_instance();
    const auto group_id = manager.generate_group_id();
    const auto sequential = kurlyk::create_rate_limit(8, 60000, true);
    auto active = std::unique_ptr<kurlyk::HttpRequest>(new kurlyk::HttpRequest());
    active->request_id = manager.generate_request_id();
    active->group_id = group_id;
    active->general_rate_limit = sequential;
    active->url = host + "/cancel";
    auto active_response = kurlyk::http_request(std::move(active));
    await(cancel_gate.reached, background, "Active cancellation target never reached the server");

    auto pending = std::unique_ptr<kurlyk::HttpRequest>(new kurlyk::HttpRequest());
    pending->request_id = manager.generate_request_id();
    pending->group_id = group_id;
    pending->general_rate_limit = sequential;
    pending->url = host + "/value";
    const auto get_before_cancel = get_count.load();
    auto pending_response = kurlyk::http_request(std::move(pending));
    std::promise<bool> settled;
    auto group_done = settled.get_future();
    manager.wait_requests_by_group_id(group_id, [&settled, &active_response, &pending_response]() {
        settled.set_value(ready(active_response) && ready(pending_response));
    });
    manager.cancel_requests_by_group_id(group_id, nullptr);
    kurlyk::core::NetworkWorker::get_instance().notify();
    await(group_done, background, "Cancelled group did not settle");
    require(group_done.get() && manager.group_request_count(group_id) == 0,
            "Group wait completed before both cancellation futures were ready");
    check_cancelled(std::move(active_response));
    check_cancelled(std::move(pending_response));
    require(get_count.load() == get_before_cancel, "Pending cancellation dispatched a physical GET");
    cancel_gate.release.set_value();

    auto next = std::unique_ptr<kurlyk::HttpRequest>(new kurlyk::HttpRequest());
    next->request_id = manager.generate_request_id();
    next->group_id = group_id;
    next->general_rate_limit = sequential;
    next->url = host + "/next";
    auto next_response = kurlyk::http_request(std::move(next));
    await(next_gate.reached, background, "Follow-up using the cancelled request's rate limit did not dispatch");
    std::promise<bool> next_settled;
    auto next_done = next_settled.get_future();
    manager.wait_requests_by_group_id(group_id, [&next_settled, &next_response]() {
        next_settled.set_value(ready(next_response));
    });
    next_gate.release.set_value();
    await(next_done, background, "Follow-up using the cancelled request's rate limit did not settle");
    require(next_done.get() && manager.group_request_count(group_id) == 0,
            "Normal group wait completed before its future was ready");
    check_ok(take(std::move(next_response), background), "ok");

    auto standalone_get = kurlyk::http_get(host + "/value", {}, {});
    require(standalone_get.first != 0, "Standalone GET did not return a request ID");
    check_ok(take(std::move(standalone_get.second), background), "ok");
    auto standalone_post = kurlyk::http_post(host + "/value", {}, {}, "payload");
    require(standalone_post.first != 0, "Standalone POST did not return a request ID");
    check_ok(take(std::move(standalone_post.second), background), "ok");
    auto standalone_request = kurlyk::http_request("GET", host + "/value", {}, {}, "");
    require(standalone_request.first != 0, "Standalone request did not return a request ID");
    check_ok(take(std::move(standalone_request.second), background), "ok");

    auto client = std::unique_ptr<HttpClient>(new HttpClient(host));
    auto destroyed_response = client->get("/destroy", {}, {});
    await(destroy_gate.reached, background, "Destruction target never reached the server");
    auto destruction = std::async(std::launch::async, [&client]() { client.reset(); });
    await(destruction, background, "HttpClient destructor did not complete");
    destruction.get();
    check_cancelled(std::move(destroyed_response));
    destroy_gate.release.set_value();

    HttpClient shutdown_client(host);
    shutdown_client.set_max_in_flight(2);
    shutdown_client.set_rate_limit(8, 60000, kurlyk::RateLimitType::RL_GENERAL, true);
    auto shutdown_response = shutdown_client.get("/shutdown", {}, {});
    await(shutdown_gate.reached, background, "Shutdown target never reached the server");
    const auto get_before_shutdown = get_count.load();
    auto shutdown_pending = shutdown_client.get("/value", {}, {});
    kurlyk::deinit();
    require(ready(shutdown_response) && ready(shutdown_pending) &&
                shutdown_client.in_flight_requests() == 0,
            "Shutdown retained the accepted future or admission slot");
    auto stopped = shutdown_response.get();
    require(stopped && stopped->ready && stopped->status_code == 499 &&
                stopped->error_code == kurlyk::utils::make_error_code(ClientError::AbortedDuringDestruction),
            "Active shutdown did not deliver the existing terminal status");
    auto undelivered = shutdown_pending.get();
    require(undelivered && undelivered->ready && undelivered->status_code == 499 &&
                !undelivered->error_code && get_count.load() == get_before_shutdown,
            "Pending shutdown did not preserve the terminal status and suppress dispatch");
    kurlyk::deinit();
    require(duplicate_completions->load() == 0, "A cleanup path completed a future more than once");
    shutdown_gate.release.set_value();

    server.stop();
    server_thread.join();
    std::cout << "HTTP future completion passed in " << argv[1] << " mode\n";
    return 0;
}
