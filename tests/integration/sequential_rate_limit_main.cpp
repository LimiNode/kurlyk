#define KURLYK_AUTO_INIT 0
#include "http_cancellation_fixture.hpp"

int main() {
    using namespace cancellation_test;

    LoopbackHttpFixture server;
    kurlyk::init(false);

    const std::uint64_t request_id_1 = kurlyk::generate_request_id();
    const std::uint64_t request_id_2 = kurlyk::generate_request_id();
    const std::uint64_t group_id_1 = kurlyk::generate_group_id();
    const std::uint64_t group_id_2 = kurlyk::generate_group_id();

    // The time quota has room for both requests so only the sequential token can block the second.
    auto limit = kurlyk::create_rate_limit(2, 60000, true);
    const auto cancelled = make_error_code(ClientError::CancelledByUser);
    RequestResult first, second;

    require(kurlyk::submit_http_request(
        server.make_request(request_id_1, group_id_1, "/first", limit),
        [&first](kurlyk::HttpResponsePtr response) { first.capture(std::move(response)); }
    ).accepted, "First sequential request was unexpectedly rejected");
    require(kurlyk::submit_http_request(
        server.make_request(request_id_2, group_id_2, "/second", limit),
        [&second](kurlyk::HttpResponsePtr response) { second.capture(std::move(response)); }
    ).accepted, "Second sequential request was unexpectedly rejected");

    server.wait_for_request("/first", first);
    require(second.calls == 0 && !server.has_held_request("/second"),
            "Second request started while the sequential limit was held by the first");
    auto& manager = kurlyk::HttpRequestManager::get_instance();
    require(manager.time_until_next_allowed({}, limit, "", "").sequential_blocked,
            "First request must hold the sequential token while active");

    // Cancelling the active request releases the sequential lock.
    bool cancel_done = false;
    kurlyk::cancel_requests_by_group_id(group_id_1, [&cancel_done]() {
        cancel_done = true;
    });
    kurlyk::process();
    require(cancel_done, "Cancellation callback for the first request was not called");
    first.require_final(499, cancelled, "First sequential request");
    require(!manager.time_until_next_allowed({}, limit, "", "").sequential_blocked,
            "Cancelling the active request must release its sequential token");

    // The peer must observe the second request before shutdown can cancel it.
    server.wait_for_request("/second", second);

    kurlyk::deinit();
    first.require_final(499, cancelled, "First sequential request after shutdown");
    second.require_final(499, make_error_code(ClientError::AbortedDuringDestruction),
                         "Second sequential request at shutdown");

    std::cout << "Sequential rate limit integration test passed\n";
    return 0;
}
