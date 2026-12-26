#define KURLYK_AUTO_INIT 0
#include "http_cancellation_fixture.hpp"

#include <atomic>
#include <future>
#include <list>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {

using cancellation_test::LoopbackHttpFixture;
using cancellation_test::RequestResult;
using cancellation_test::require;
using kurlyk::HttpRequestManager;
using kurlyk::HttpResponsePtr;
using kurlyk::utils::ClientError;
using kurlyk::utils::make_error_code;
const std::chrono::seconds deadline(10);
const std::chrono::milliseconds now(0);
const auto cancelled = make_error_code(ClientError::CancelledByUser);

void test_snapshot() {
    kurlyk::init(false);
    LoopbackHttpFixture server;
    const auto id = kurlyk::generate_request_id();
    const auto group = kurlyk::generate_group_id();
    const auto limit = kurlyk::create_rate_limit(1, 60000, true);
    auto& manager = HttpRequestManager::get_instance();
    int acks = 0, idle = 0, errors = 0;
    kurlyk::add_error_handler([&errors](const std::exception&, const char*, const char*, int, const char*) {
        ++errors;
    });
    const auto throwing = []() { throw std::runtime_error("expected notification failure"); };
    auto first = kurlyk::http_request(server.make_request(id, group, "/cancel", limit));
    manager.wait_requests_by_group_id(group, throwing);
    manager.wait_requests_by_group_id(group, [&idle]() { ++idle; });

    require(kurlyk::try_cancel_request_by_id(id, throwing), "Rejected a valid intent");
    const auto ack = [&first, &acks]() {
        require(first.wait_for(now) == std::future_status::ready, "Acknowledged before future publication");
        ++acks;
    };
    require(kurlyk::try_cancel_request_by_id(id, ack), "Rejected duplicate cancellation");
    require(kurlyk::try_cancel_requests_by_group_id(group, ack), "Rejected group cancellation");
    // All previous intents must exclude this new admission, even with reused IDs.
    RequestResult second;
    require(kurlyk::http_request(server.make_request(id, group, "/next", limit),
        [&second](HttpResponsePtr response) { second.capture(std::move(response)); }), "Rejected new group member");
    require(first.wait_for(now) == std::future_status::timeout && acks == 0, "Cancellation was synchronous");
    server.wait_for_request("/next", second);
    require(!server.has_held_request("/cancel"), "Cancelled pending request reached the peer");
    require(acks == 2 && errors == 1 && idle == 0 && manager.group_request_count(group) == 1,
            "Wrong cancellation, exception or admission counts");
    require(first.get()->error_code == cancelled, "Pending cancellation did not win");
    server.respond_ok("/next");
    server.wait_for([&second]() { return second.calls == 1; }, "later admission");
    second.require_final(200, {}, "Later admission");
    require(errors == 2 && idle == 1 && !manager.has_requests_by_group_id(group),
            "A throwing waiter suppressed another waiter");
    require(kurlyk::try_cancel_request_by_id(id, [&acks]() { ++acks; }), "Completed ID was rejected");
    require(kurlyk::try_cancel_requests_by_group_id(0, [&acks]() { ++acks; }), "Zero group was rejected");
    kurlyk::process();
    require(acks == 4 && second.calls == 1, "Late cancellation did not settle once");
    kurlyk::deinit();
}

void test_client() {
    kurlyk::init(false);
    LoopbackHttpFixture server;
    kurlyk::HttpClient client(server.origin());
    RequestResult peer;
    const auto one = client.request_with_id("GET", "/one", {}, {}, "",
        [&peer](HttpResponsePtr response) { peer.capture(std::move(response)); });
    auto two = client.request_with_id("GET", "/two", {}, {}, "");
    require(one && two.first && one != two.first, "Client IDs were not unique");
    server.wait_for_request("/one", peer);
    server.wait_for([&server]() { return server.has_held_request("/two"); }, "second active request");
    int acks = 0;
    require(kurlyk::try_cancel_request_by_id(two.first, [&acks]() { ++acks; }),
            "Client future cancellation was rejected");
    kurlyk::process();
    require(acks == 1 && two.second.wait_for(now) == std::future_status::ready &&
            two.second.get()->error_code == cancelled, "Wrong targeted future result");
    require(client.in_flight_requests() == 1 && !peer.calls, "Unrelated request was cancelled");
    require(client.try_cancel_requests([&client, &acks]() {
        require(!client.in_flight_requests(), "Group acknowledged with an outstanding request");
        ++acks;
    }), "Client group cancellation was rejected");
    require(acks == 1, "Group cancellation reentered caller");
    kurlyk::process();
    peer.require_final(499, cancelled, "Client group");
    require(acks == 2, "Client group cancellation was not acknowledged");

    auto pending = client.get("/manual", {}, {});
    client.cancel_requests();
    require(pending.wait_for(now) == std::future_status::ready && pending.get()->error_code == cancelled,
            "Blocking cancellation did not progress without a separate manual pump");
    require(client.wait_requests_for(now), "Empty group wait requires a pump");
    {
        kurlyk::HttpClient scoped(server.origin());
        require(scoped.get("/discard", {}, {}, [&acks](HttpResponsePtr result) {
            require(result->ready && result->error_code == cancelled, "Destructor missed manual request");
            ++acks;
        }), "Scoped request was rejected");
    }
    require(acks == 3, "Destructor failed to settle pending client");
    kurlyk::deinit();
}

/// \brief Fails at insertion without depending on an allocator or an STL implementation.
struct UnavailableQueue {
    /// \brief Rejects the context before taking ownership.
    void push_back(std::unique_ptr<kurlyk::HttpRequestContext>&&) {
        throw std::runtime_error("queue unavailable");
    }
};

/// \brief Verifies rollback for a new group and an existing admission.
void test_queue_rollback() {
    kurlyk::detail::HttpGroupMap groups;
    std::unique_ptr<kurlyk::HttpRequestContext> context(new kurlyk::HttpRequestContext());
    UnavailableQueue unavailable;
    const auto reject = [&groups, &context, &unavailable]() {
        try {
            kurlyk::detail::enqueue_http_request(unavailable, groups, 7, context);
            require(false, "Queue failure did not propagate");
        } catch (const std::runtime_error&) {
            require(static_cast<bool>(context), "Failed insertion consumed the request");
        }
    };

    reject();
    require(groups.empty(), "Failed first submission left an idle group in the manager");
    std::list<std::unique_ptr<kurlyk::HttpRequestContext>> pending;
    kurlyk::detail::enqueue_http_request(pending, groups, 7, context);
    require(pending.size() == 1 && !context && groups.at(7).outstanding == 1 &&
            groups.at(7).admitted == 1, "Retry did not commit exactly one admission");
    context.reset(new kurlyk::HttpRequestContext());
    reject();
    require(pending.size() == 1 && groups.at(7).outstanding == 1 && groups.at(7).admitted == 1,
            "Failed insertion changed an existing admission");
    kurlyk::detail::enqueue_http_request(pending, groups, 7, context);
    require(pending.size() == 2 && !context && groups.at(7).outstanding == 2 &&
            groups.at(7).admitted == 2, "Retry on an existing group lost an admission");
}

void test_admission() {
    test_queue_rollback();
    kurlyk::init(false);
    LoopbackHttpFixture server;
    kurlyk::HttpClient client(server.origin());
    client.set_max_in_flight(1);
    std::promise<void> start;
    auto gate = start.get_future().share();
    std::atomic<int> admitted(0), callbacks(0);
    std::vector<std::thread> threads;
    for (int i = 0; i < 12; ++i) {
        threads.emplace_back([gate, &client, &admitted, &callbacks]() {
            gate.wait();
            if (client.request_with_id("GET", "/pending", {}, {}, "",
                    [&client, &callbacks](HttpResponsePtr result) {
                        require(result && result->ready && result->error_code == cancelled,
                                "Wrong terminal response after concurrent admission");
                        require(!client.get("/nested", {}, {}, [](HttpResponsePtr) {
                            require(false, "A refused request ran after cancellation");
                        }), "Cancellation released the slot inside the final callback");
                        ++callbacks;
                    })) ++admitted;
        });
    }
    start.set_value();
    for (auto& thread : threads) thread.join();
    require(admitted == 1 && callbacks == 0 && client.in_flight_requests() == 1,
            "Concurrent submissions exceeded the client cap");
    auto rejected = client.request_with_id("GET", "/rejected", {}, {}, "");
    require(rejected.second.wait_for(now) == std::future_status::ready &&
            rejected.second.get()->error_code == make_error_code(ClientError::QueueLimitExceeded),
            "Expected an immediate admission failure");
    client.cancel_requests();
    require(callbacks == 1 && client.in_flight_requests() == 0, "Incorrect post-cancel client count");
    auto next = client.get("/next", {}, {});
    client.cancel_requests();
    require(next.get()->error_code == cancelled, "Client cap did not reopen");
    kurlyk::deinit();
}

void test_callback_cancel() {
    kurlyk::init(false);
    LoopbackHttpFixture server;
    kurlyk::HttpClient client(server.origin());
    RequestResult first, other;
    int acks = 0;
    bool inside = false;
    require(client.get("/first", {}, {}, [&client, &first, &inside, &acks](HttpResponsePtr result) {
        inside = true;
        first.capture(std::move(result));
        require(!client.wait_requests_for(now), "Callback must not await its own group");
        bool threw = false;
        try { client.wait_requests(); } catch (const std::logic_error&) { threw = true; }
        require(threw, "Recursive wait did not throw");
        client.cancel_requests();
        require(client.try_cancel_requests([&inside, &acks]() {
            require(!inside, "Nested acknowledgement from a response callback");
            ++acks;
        }), "Could not register cancellation from a callback");
        kurlyk::process();
        require(client.in_flight_requests() == 2, "Recursive processing ran a sibling callback");
        inside = false;
    }), "First request rejected");
    require(client.get("/other", {}, {}, [&inside, &other](HttpResponsePtr result) {
        require(!inside, "Nested sibling response");
        other.capture(std::move(result));
    }), "Other request rejected");
    server.wait_for_request("/first", first);
    server.wait_for_request("/other", other);
    server.respond_ok("/first");
    server.wait_for([&acks]() { return acks == 1; }, "callback cancellation");
    first.require_final(200, {}, "Completion won the race");
    other.require_final(499, cancelled, "Sibling cancelled from response callback");
    require(!client.in_flight_requests(), "Callback left the client busy");
    kurlyk::deinit();
}

// Keep the processor inside a response callback while producers register
// cancellation, race the stop request, and observe a definite rejection.
void test_stop_race(bool background) {
    kurlyk::init(background);
    LoopbackHttpFixture server;
    kurlyk::HttpClient client(server.origin());
    auto& worker = kurlyk::core::NetworkWorker::get_instance();
    std::promise<void> entered, released, start;
    auto gate = released.get_future();
    auto race = start.get_future().share();
    std::thread::id processor;
    std::atomic<int> accepted(0), acks(0), legacy(0), responses(0), stopped(0);
    const auto ack = [&processor, &acks]() {
        require(processor == std::this_thread::get_id(), "Accepted cancellation changed thread");
        ++acks;
    };
    const auto legacy_ack = [&processor, &legacy]() {
        require(processor == std::this_thread::get_id(), "Stopping acknowledgement changed thread");
        ++legacy;
    };
    require(kurlyk::http_request(std::unique_ptr<kurlyk::HttpRequest>(),
        [&entered, &gate, &processor, &legacy_ack](HttpResponsePtr result) {
            require(result && result->ready && result->status_code == 400, "Invalid request not completed");
            processor = std::this_thread::get_id();
            entered.set_value();
            gate.wait();
            kurlyk::cancel_request_by_id(0, legacy_ack);
            kurlyk::shutdown(); // No self-join, including the manual processor.
        }), "Failed to post gate");
    std::thread pump;
    if (!background) pump = std::thread([]() { kurlyk::process(); });
    require(entered.get_future().wait_for(deadline) == std::future_status::ready, "Processor not gated");

    const auto response = [&processor, &responses, &legacy_ack](HttpResponsePtr result) {
        require(processor == std::this_thread::get_id() && result && result->ready &&
                result->error_code == cancelled, "Unexpected cancellation result or callback thread");
        ++responses;
        kurlyk::cancel_requests_by_group_id(0, legacy_ack);
    };
    const auto id = client.request_with_id("GET", "/held", {}, {}, "", response);
    require(id != 0 && client.get("/group", {}, {}, response), "Client request admission failed");
    auto pending = kurlyk::http_request(server.make_request(kurlyk::generate_request_id(), 0, "/shutdown"));

    auto submit = std::async(std::launch::async, [id, &client, &ack]() {
        return kurlyk::try_cancel_request_by_id(id, ack) && client.try_cancel_requests(ack) &&
               kurlyk::try_cancel_requests_by_group_id(0, ack);
    });
    require(submit.wait_for(deadline) == std::future_status::ready && submit.get(),
            "Cancellation registration waited for the gated processor");
    accepted = 3;
    require(!acks.load() && !responses.load(), "Processor gate was bypassed");

    const int producers = 6, attempts = 64;
    std::vector<std::thread> threads;
    for (int i = 0; i < producers; ++i) {
        threads.emplace_back([race, id, attempts, &ack, &legacy_ack, &accepted]() {
            race.wait();
            for (int j = 0; j < attempts; ++j) {
                if (kurlyk::try_cancel_request_by_id(id, ack)) ++accepted;
                kurlyk::cancel_requests_by_group_id(0, legacy_ack);
            }
        });
    }
    const auto stop = [race, &stopped]() {
        race.wait();
        kurlyk::deinit();
        ++stopped;
    };
    std::thread stop_a(stop), stop_b(stop);
    start.set_value();
    for (auto& thread : threads) thread.join();
    const auto limit = std::chrono::steady_clock::now() + deadline;
    while (!worker.is_stopping() && std::chrono::steady_clock::now() < limit) std::this_thread::yield();
    require(worker.is_stopping() && stopped.load() == 0, "Stop failed to wait for active processor");
    require(!client.try_cancel_requests(ack) && !kurlyk::try_cancel_request_by_id(id, ack),
            "Stopping worker accepted another cancellation");
    auto refused = client.get("/refused", {}, {});
    require(refused.wait_for(now) == std::future_status::ready &&
            refused.get()->error_code == make_error_code(ClientError::ShuttingDown),
            "Request admitted during stop");
    require(!legacy.load() && !acks.load() && !responses.load(), "Notification escaped the gate");
    released.set_value();
    if (pump.joinable()) pump.join();
    stop_a.join();
    stop_b.join();
    require(stopped == 2 && acks == accepted && legacy == producers * attempts + 3 &&
            responses == 2 && !client.in_flight_requests(), "Shutdown lost or duplicated a notification");
    require(pending.wait_for(now) == std::future_status::ready && pending.get()->status_code == 499,
            "Shutdown left a request pending");
    require(!kurlyk::try_cancel_requests_by_group_id(0, ack) && acks == accepted,
            "Stopped worker accepted or delivered an intent");
    bool inline_ack = false;
    kurlyk::cancel_request_by_id(0, [&inline_ack]() { inline_ack = true; });
    require(inline_ack, "Stopped legacy cancellation did not acknowledge immediately");
    require(kurlyk::cancel_requests_by_group_id(0).wait_for(now) == std::future_status::ready,
            "Post-stop legacy future remained unresolved");
    std::cout << "accepted=" << accepted << " acknowledged=" << acks << " legacy=" << legacy << '\n';
}

void test_self_stop(bool background) {
    kurlyk::init(background);
    std::promise<void> requested;
    int acks = 0;
    require(kurlyk::try_cancel_request_by_id(0, [&requested, &acks]() {
        kurlyk::deinit();
        kurlyk::cancel_requests_by_group_id(0, [&acks]() { ++acks; });
        requested.set_value();
    }), "Self-stop intent was rejected");
    if (!background) kurlyk::process();
    require(requested.get_future().wait_for(deadline) == std::future_status::ready,
            "Processor waited for its own shutdown");
    kurlyk::deinit();
    require(acks == 1, "Self-stop lost an acknowledgement");
}

} // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "snapshot") test_snapshot();
    else if (mode == "client") test_client();
    else if (mode == "admission") test_admission();
    else if (mode == "callback") test_callback_cancel();
    else if (mode == "stop_manual") test_stop_race(false);
    else if (mode == "stop_background") test_stop_race(true);
    else if (mode == "self_manual") test_self_stop(false);
    else if (mode == "self_background") test_self_stop(true);
    else require(false, "Unknown cancellation test mode");
    std::cout << "HTTP cancellation " << mode << " passed\n";
}
