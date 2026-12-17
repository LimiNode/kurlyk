#define KURLYK_AUTO_INIT 0
#include "http_cancellation_fixture.hpp"

#include <atomic>
#include <future>
#include <stdexcept>

namespace {

using cancellation_test::LoopbackHttpFixture;
using cancellation_test::RequestResult;
using cancellation_test::require;
using kurlyk::HttpRequestManager;
using kurlyk::HttpResponsePtr;
using kurlyk::utils::ClientError;
using kurlyk::utils::make_error_code;
const std::chrono::seconds deadline(5);

struct ErrorReporter {
    bool* armed;
    int* calls;

    ErrorReporter(bool& fail_copy, int& count) : armed(&fail_copy), calls(&count) {}
    ErrorReporter(const ErrorReporter& source) : armed(source.armed), calls(source.calls) {
        if (*armed) throw std::runtime_error("Copy during error dispatch");
    }

    void operator()(const std::exception&, const char*, const char*, int, const char*) const {
        ++*calls;
        throw std::runtime_error("Reporter failure");
    }
};

void test_error_reporting() {
    kurlyk::init(false);
    auto& manager = HttpRequestManager::get_instance();
    auto& worker = kurlyk::core::NetworkWorker::get_instance();
    int errors = 0, delivered = 0;
    bool armed = false;
    kurlyk::add_error_handler(ErrorReporter(armed, errors));
    armed = true;
    manager.wait_requests_by_group_id(0, []() { throw std::runtime_error("Idle waiter"); });
    manager.wait_requests_by_group_id(0, [&delivered]() { ++delivered; });
    kurlyk::process();
    require(!worker.is_worker_thread(), "Exception stranded the manual processor");
    kurlyk::cancel_request_by_id(0, [&delivered]() { ++delivered; });
    kurlyk::process();
    kurlyk::deinit();
    require(errors == 1 && delivered == 2, "A failing reporter lost sibling callbacks");
}

struct ThrowingManager : kurlyk::core::INetworkTaskManager {
    mutable std::atomic<bool> polled{false};
    mutable std::promise<void> entered;
    int drains = 0;

    void process() override {}
    void shutdown() override { ++drains; }
    bool is_loaded() const override {
        if (!polled.exchange(true)) {
            entered.set_value();
            throw std::runtime_error("Polling failed");
        }
        return false;
    }
};

void test_manager_poll() {
    static ThrowingManager manager;
    auto polled = manager.entered.get_future();
    kurlyk::core::NetworkWorker::get_instance().register_manager(&manager);
    kurlyk::init(true);
    require(polled.wait_for(deadline) == std::future_status::ready, "Manager was never polled");
    auto pending = kurlyk::http_request(std::unique_ptr<kurlyk::HttpRequest>());
    int acknowledgements = 0;
    kurlyk::cancel_request_by_id(0, [&acknowledgements]() { ++acknowledgements; });
    kurlyk::deinit();
    require(manager.drains == 1 && acknowledgements == 1 &&
            pending.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready && pending.get(),
            "Polling exception abandoned the background processor");
}

void test_terminal_claim() {
    kurlyk::HttpRequestContext context;
    unsigned responses = 0, releases = 0, groups = 0;
    context.callback = [&responses](HttpResponsePtr) { ++responses; };
    context.on_complete = [&releases]() { ++releases; };
    context.on_group_complete = [&groups]() { ++groups; };
    context.invoke_final_callback(HttpResponsePtr(new kurlyk::HttpResponse()));
    context.invoke_final_callback(HttpResponsePtr(new kurlyk::HttpResponse()));
    context.complete();
    require(responses == 1 && releases == 1 && groups == 1,
            "Repeated terminal completion delivered a duplicate response or release");
}

void test_manual_affinity() {
    kurlyk::init(false);
    auto& manager = HttpRequestManager::get_instance();
    const auto group = manager.generate_group_id();
    std::atomic<int> calls(0);
    const auto producer = std::this_thread::get_id();
    const auto signal = [producer, &calls]() {
        require(std::this_thread::get_id() != producer, "Manual notification reentered the producer");
        require(kurlyk::core::NetworkWorker::get_instance().is_worker_thread(),
                "Manual processor did not own callback delivery");
        ++calls;
    };
    kurlyk::cancel_request_by_id(0, signal);
    kurlyk::cancel_request_by_id(manager.generate_request_id(), signal);
    kurlyk::cancel_requests_by_group_id(0, signal);
    kurlyk::cancel_requests_by_group_id(group, signal);
    manager.wait_requests_by_group_id(group, signal);
    require(calls.load() == 0, "Notifications must wait for process()");
    std::thread pump([]() { kurlyk::process(); });
    pump.join();
    kurlyk::deinit();
    require(calls.load() == 5, "Incorrect number of manual notifications");
}

void test_transport_error() {
    kurlyk::init(true);
    auto& manager = HttpRequestManager::get_instance();
    const auto producer = std::this_thread::get_id();
    const auto group = manager.generate_group_id();
    std::unique_ptr<kurlyk::HttpRequest> request(new kurlyk::HttpRequest());
    request->url = "http://[";
    request->method = "GET";
    request->group_id = group;
    std::promise<void> delivered;
    auto done = delivered.get_future();
    int calls = 0;
    require(manager.add_request(std::move(request), [producer, group, &calls, &delivered](HttpResponsePtr response) {
        require(std::this_thread::get_id() != producer &&
                kurlyk::core::NetworkWorker::get_instance().is_worker_thread(),
                "Transport error reentered the producer");
        require(response && response->ready && response->error_code == make_error_code(CURLE_URL_MALFORMAT),
                "Malformed URL produced an unexpected terminal result");
        require(HttpRequestManager::get_instance().group_request_count(group) == 1,
                "Admission released during the user's callback");
        ++calls;
        delivered.set_value();
    }), "Direct manager request rejected");
    require(done.wait_for(deadline) == std::future_status::ready, "Transport error was lost");
    kurlyk::deinit();
    require(calls == 1 && manager.group_request_count(group) == 0, "Transport error accounting mismatch");
}

void test_background_lock() {
    kurlyk::init(true);
    std::promise<void> entered, released, finished;
    auto gate = released.get_future();
    auto done = finished.get_future();
    std::thread::id processor;
    require(kurlyk::http_request(std::unique_ptr<kurlyk::HttpRequest>(),
        [&entered, &gate, &processor](HttpResponsePtr response) {
            require(response && response->ready && response->status_code == 400, "Missing request error");
            processor = std::this_thread::get_id();
            entered.set_value();
            gate.wait();
        }), "Invalid request was not admitted");
    require(entered.get_future().wait_for(deadline) == std::future_status::ready, "Worker never entered callback");
    // A user callback must not hold the manager registration lock.
    auto producer = std::async(std::launch::async, [&finished, &processor]() {
        kurlyk::init(true);
        kurlyk::cancel_request_by_id(0, [&finished, &processor]() {
            require(std::this_thread::get_id() == processor, "Callback delivered outside the worker");
            finished.set_value();
        });
    });
    require(producer.wait_for(deadline) == std::future_status::ready, "Response callback held a worker lock");
    producer.get();
    require(done.wait_for(std::chrono::milliseconds(0)) == std::future_status::timeout,
            "Acknowledgement ran while the processor was gated");
    released.set_value();
    require(done.wait_for(deadline) == std::future_status::ready, "Missing worker acknowledgement");
    kurlyk::deinit();
}

void test_retry_peer(bool shutdown) {
    kurlyk::init(false);
    LoopbackHttpFixture server;
    const auto id = kurlyk::generate_request_id();
    const auto group = kurlyk::generate_group_id();
    auto retry = server.make_request(id, group, "/retry");
    retry->set_retry_attempts(2, 60000);
    retry->set_valid_statuses({201});
    RequestResult final, peer;
    int attempts = 0;
    require(kurlyk::http_request(std::move(retry), [&attempts, &final](HttpResponsePtr response) {
        if (response->ready) final.capture(std::move(response));
        else ++attempts;
    }), "Retry request was not admitted");
    require(kurlyk::http_request(server.make_request(kurlyk::generate_request_id(), 0, "/peer"),
        [&peer](HttpResponsePtr response) { peer.capture(std::move(response)); }), "Peer request was not admitted");
    server.wait_for_request("/retry", final);
    server.wait_for_request("/peer", peer);
    server.respond_ok("/retry");
    server.wait_for([&attempts]() { return attempts != 0; }, "first retry notification");

    if (shutdown) {
        kurlyk::deinit();
        final.require_final(499, make_error_code(CURLE_OK), "Shutdown of a retry with a held peer");
        peer.require_final(499, make_error_code(ClientError::AbortedDuringDestruction), "Active shutdown");
    } else {
        auto ack = kurlyk::cancel_request_by_id(id);
        kurlyk::process();
        require(ack.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready,
                "Retry cancellation was not acknowledged");
        final.require_final(499, make_error_code(ClientError::CancelledByUser), "Cancelled retry with a held peer");
        require(peer.calls == 0, "Targeted cancellation reached an unrelated peer");
        server.respond_ok("/peer");
        server.wait_for([&peer]() { return peer.calls != 0; }, "unrelated peer");
        peer.require_final(200, {}, "Unrelated peer");
        kurlyk::deinit();
    }
    require(attempts == 1 && final.calls == 1 &&
            HttpRequestManager::get_instance().group_request_count(group) == 0,
            "A retry was revived or its group remained busy");
}

} // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "terminal") test_terminal_claim();
    else if (mode == "errors") test_error_reporting();
    else if (mode == "poll") test_manager_poll();
    else if (mode == "transport") test_transport_error();
    else if (mode == "manual") test_manual_affinity();
    else if (mode == "background") test_background_lock();
    else if (mode == "retry") test_retry_peer(false);
    else if (mode == "shutdown") test_retry_peer(true);
    else require(false, "Unknown HTTP processing test mode");
    std::cout << "HTTP processing " << mode << " passed\n";
}
