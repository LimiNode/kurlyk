#define KURLYK_AUTO_INIT 0
#include "http_cancellation_fixture.hpp"

using namespace cancellation_test;

int main() {
    kurlyk::init(false);
    LoopbackHttpFixture server;

    auto limit = kurlyk::create_rate_limit(1, 60000);
    const long limit_id = limit->id();

    kurlyk::HttpClient handle_client(server.origin());
    require(handle_client.set_rate_limit_handle(limit), "set_rate_limit_handle rejected a valid handle");
    require(handle_client.assign_rate_limit_handle(limit), "assign_rate_limit_handle rejected a valid handle");
    require(!handle_client.set_rate_limit_handle(kurlyk::HttpRateLimitHandlePtr()),
            "set_rate_limit_handle accepted an empty handle");

    RequestResult first, second, lookup;
    require(handle_client.get("/handle-1", {}, {},
        [&first](kurlyk::HttpResponsePtr response) { first.capture(std::move(response)); }),
        "First handle-client request was rejected");
    server.wait_for_request("/handle-1", first);
    require(kurlyk::remove_limit(limit_id), "remove_limit(id) failed for a registered handle");

    require(handle_client.get("/handle-2", {}, {}, limit,
        [&second](kurlyk::HttpResponsePtr response) { second.capture(std::move(response)); }),
        "Per-request handle overload was rejected");

    kurlyk::HttpClient id_client(server.origin());
    require(!id_client.set_rate_limit_id(limit_id), "set_rate_limit_id found a removed manager-owned handle");
    require(!id_client.assign_rate_limit_id(limit_id), "assign_rate_limit_id found a removed manager-owned handle");

    require(id_client.get("/id-lookup", {}, {}, limit_id,
        [&lookup](kurlyk::HttpResponsePtr response) { lookup.capture(std::move(response)); }),
        "Per-request ID overload was rejected");

    server.wait_for_request("/id-lookup", lookup);
    require(!second.calls && !server.has_held_request("/handle-2"),
            "Per-request handle bypassed the retired manager limit");

    kurlyk::deinit();
    const auto aborted = make_error_code(ClientError::AbortedDuringDestruction);
    first.require_final(499, aborted, "First request");
    lookup.require_final(499, aborted, "Removed ID lookup");
    second.require_final(499, make_error_code(CURLE_OK), "Pending handle");

    limit.reset();
    std::cout << "HTTP client rate limit API integration test passed" << std::endl;
    return 0;
}
