#define KURLYK_AUTO_INIT 0
#include <kurlyk.hpp>

#include <iostream>

int main() {
    // Use manual processing so cancellation wins before any network I/O.
    kurlyk::init(false);
    if (!kurlyk::set_max_total_receive_memory_bytes(64u * 1024u * 1024u)) return 1;

    kurlyk::HttpClient client("https://example.org");
    client.set_max_receive_memory_bytes(16u * 1024u * 1024u);
    client.set_max_response_body_bytes(4u * 1024u * 1024u);

    auto single = client.request_with_id("GET", "/first", {}, {}, "");
    bool acknowledged = false;
    const bool registered = kurlyk::try_cancel_request_by_id(single.first, [&acknowledged]() {
        acknowledged = true;
    });

    // A group intent takes a snapshot of the client's current requests.
    auto other = client.get("/second", {}, {});
    bool group_done = false;
    const bool group_registered = client.try_cancel_requests([&group_done]() {
        group_done = true;
    });
    if (!registered || !group_registered || acknowledged || group_done) {
        kurlyk::deinit();
        return 1;
    }

    // Never block a manual processor on a future that still needs a pump.
    kurlyk::process();
    kurlyk::deinit();
    const auto cancelled = kurlyk::utils::make_error_code(kurlyk::utils::ClientError::CancelledByUser);
    if (!acknowledged || !group_done || single.second.get()->error_code != cancelled ||
        other.get()->error_code != cancelled || kurlyk::receive_memory_bytes() != 0) return 1;

    std::cout << "Both requests settled and both cancellations were acknowledged.\n";
    return 0;
}
