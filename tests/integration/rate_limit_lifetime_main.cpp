#define KURLYK_AUTO_INIT 0
#include "http_cancellation_fixture.hpp"

using namespace cancellation_test;

int main() {
    kurlyk::init(false);
    LoopbackHttpFixture server;

    auto limit = kurlyk::create_rate_limit(1, 60000);
    const long limit_id = limit->id();
    RequestResult first, second;
    require(kurlyk::submit_http_request(
        server.make_request(kurlyk::generate_request_id(), kurlyk::generate_group_id(), "/first", limit),
        [&first](kurlyk::HttpResponsePtr response) { first.capture(std::move(response)); }
    ).accepted, "First limited request was unexpectedly rejected");
    server.wait_for_request("/first", first);
    require(kurlyk::remove_limit(limit), "Removing a registered limit by handle failed");

    require(kurlyk::submit_http_request(
        server.make_request(kurlyk::generate_request_id(), kurlyk::generate_group_id(), "/second", limit),
        [&second](kurlyk::HttpResponsePtr response) { second.capture(std::move(response)); }
    ).accepted, "Second limited request was unexpectedly rejected");

    server.respond_ok("/first");
    server.wait_for([&first]() { return first.calls != 0; }, "first limited response");
    first.require_final(200, {}, "First limited response");
    kurlyk::process();
    require(!second.calls && !server.has_held_request("/second"),
            "Second request bypassed the limit retained by its copied handle");

    kurlyk::deinit();
    second.require_final(499, make_error_code(CURLE_OK), "Second rate-limited request");
    limit.reset();
    require(!kurlyk::remove_limit(limit_id), "Limit registry entry survived after the last handle was released");

    std::cout << "HTTP rate limit lifetime integration test passed" << std::endl;
    return 0;
}
