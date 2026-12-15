#define KURLYK_AUTO_INIT 0
#include "http_cancellation_fixture.hpp"

int main() {
    using namespace cancellation_test;

    LoopbackHttpFixture server;
    kurlyk::init(false);

    const std::uint64_t request_id_a = kurlyk::generate_request_id();
    const std::uint64_t request_id_b = kurlyk::generate_request_id();
    const std::uint64_t request_id_c = kurlyk::generate_request_id();
    const std::uint64_t request_id_d = kurlyk::generate_request_id();
    const std::uint64_t group_id = kurlyk::generate_group_id();
    const std::uint64_t other_group_id = kurlyk::generate_group_id();

    require(request_id_a != request_id_b, "Request IDs must be unique");
    require(group_id != other_group_id, "Group IDs must be unique");

    auto limit = kurlyk::create_rate_limit(1, 60000);
    const auto cancelled = make_error_code(ClientError::CancelledByUser);
    const auto curl_ok = make_error_code(CURLE_OK);
    RequestResult a, b, c, d;

    require(kurlyk::submit_http_request(
        server.make_request(request_id_a, group_id, "/request-a", limit),
        [&a](kurlyk::HttpResponsePtr response) { a.capture(std::move(response)); }
    ).accepted, "Request A was unexpectedly rejected");
    require(kurlyk::submit_http_request(
        server.make_request(request_id_b, group_id, "/request-b", limit),
        [&b](kurlyk::HttpResponsePtr response) { b.capture(std::move(response)); }
    ).accepted, "Request B was unexpectedly rejected");
    require(kurlyk::submit_http_request(
        server.make_request(request_id_c, other_group_id, "/request-c", limit),
        [&c](kurlyk::HttpResponsePtr response) { c.capture(std::move(response)); }
    ).accepted, "Request C was unexpectedly rejected");
    require(kurlyk::submit_http_request(
        server.make_request(request_id_d, 0, "/request-d", limit),
        [&d](kurlyk::HttpResponsePtr response) { d.capture(std::move(response)); }
    ).accepted, "Request D was unexpectedly rejected");

    // The first request is active at the peer and the shared limit keeps the others pending.
    server.wait_for_request("/request-a", a);
    require(!server.has_held_request("/request-b") && !server.has_held_request("/request-c") &&
            !server.has_held_request("/request-d"), "Only request A should reach the server");

    bool cancel_zero_done = false;
    kurlyk::cancel_requests_by_group_id(0, [&cancel_zero_done]() {
        cancel_zero_done = true;
    });
    kurlyk::process();
    require(cancel_zero_done, "Group zero cancellation callback was not called");
    require(a.calls + b.calls + c.calls + d.calls == 0, "Group zero cancellation must leave requests outstanding");

    bool cancel_one_done = false;
    kurlyk::cancel_request_by_id(request_id_a, [&cancel_one_done]() {
        cancel_one_done = true;
    });
    kurlyk::process();
    require(cancel_one_done, "Single request cancellation callback was not called");
    a.require_final(499, cancelled, "Active request A");
    require(b.calls + c.calls + d.calls == 0, "Cancelling A must leave all other requests outstanding");

    bool cancel_group_done = false;
    kurlyk::cancel_requests_by_group_id(group_id, [&cancel_group_done]() {
        cancel_group_done = true;
    });
    kurlyk::process();
    require(cancel_group_done, "Group cancellation callback was not called");
    b.require_final(499, cancelled, "Pending request B");
    require(c.calls + d.calls == 0, "Cancelling the group must leave other requests outstanding");

    bool cancel_other_group_done = false;
    kurlyk::cancel_requests_by_group_id(other_group_id, [&cancel_other_group_done]() {
        cancel_other_group_done = true;
    });
    kurlyk::process();
    require(cancel_other_group_done, "Other group cancellation callback was not called");
    c.require_final(499, cancelled, "Pending request C");
    require(d.calls == 0, "Cancelling the other group must leave D outstanding");

    const std::uint64_t completed_id = kurlyk::generate_request_id();
    const std::uint64_t completed_group = kurlyk::generate_group_id();
    RequestResult completed;
    require(kurlyk::submit_http_request(
        server.make_request(completed_id, completed_group, "/completed"),
        [&completed](kurlyk::HttpResponsePtr response) { completed.capture(std::move(response)); }
    ).accepted, "Request to complete was unexpectedly rejected");
    server.wait_for_request("/completed", completed);
    server.respond_ok("/completed");
    server.wait_for([&completed]() { return completed.calls != 0; }, "successful HTTP completion");
    completed.require_final(200, {}, "Completed request");

    int completed_request_cancel_acks = 0;
    int completed_group_cancel_acks = 0;
    kurlyk::cancel_request_by_id(completed_id, [&completed_request_cancel_acks]() { ++completed_request_cancel_acks; });
    kurlyk::cancel_requests_by_group_id(completed_group, [&completed_group_cancel_acks]() { ++completed_group_cancel_acks; });
    kurlyk::process();
    require(completed_request_cancel_acks == 1 && completed_group_cancel_acks == 1,
            "Cancelling a completed request and its group must acknowledge both calls once");
    completed.require_final(200, {}, "Completed request after cancellation");
    require(d.calls == 0, "The ungrouped request must remain pending until shutdown");

    kurlyk::deinit();
    a.require_final(499, cancelled, "Active request A after shutdown");
    b.require_final(499, cancelled, "Pending request B after shutdown");
    c.require_final(499, cancelled, "Pending request C after shutdown");
    d.require_final(499, curl_ok, "Ungrouped pending request D at shutdown");
    completed.require_final(200, {}, "Completed request after shutdown");

    limit.reset();
    std::cout << "HTTP request/group cancellation integration test passed\n";
    return 0;
}
