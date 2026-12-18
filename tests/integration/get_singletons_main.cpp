#include <iostream>
#include <kurlyk.hpp>
#include <type_traits>

namespace {

// Check both a partial initializer and the full released C++17 prefix. A new
// numeric member in the middle can silently change the timeouts or body cap.
bool check_request_aggregate() {
    static_assert(std::is_aggregate<kurlyk::HttpRequest>::value, "Keep HttpRequest an aggregate");
    const kurlyk::HttpRequest partial{
        42, 17, {}, "http://127.0.0.1", "POST", "payload",
        "agent", "identity", "cookies", "token", "cert", "key", "ca", "ca-path",
        "proxy", "auth", kurlyk::ProxyType::PROXY_HTTP, false,
        std::string("127.0.0.1"), true, false, 5, true, false, true, 20, 7
    };
    const kurlyk::HttpRequest full{
        42, 17, {}, "http://127.0.0.1", "POST", "payload",
        "agent", "identity", "cookies", "token", "cert", "key", "ca", "ca-path",
        "proxy", "auth", kurlyk::ProxyType::PROXY_HTTP, false,
        std::string("127.0.0.1"), true, false, 5, true, false, true, 20, 7,
        {}, {}, "general", "specific", {201, 202}, 3, 125, true, false, true
    };
    return partial.timeout == 20 && partial.connect_timeout == 7 &&
           partial.max_response_body_bytes == 0 && !partial.direct_connection &&
           partial.max_receive_memory_bytes == 0 && full.max_receive_memory_bytes == 0 &&
           full.interface_name == "127.0.0.1" && full.use_interface && full.streaming &&
           full.timeout == 20 && full.connect_timeout == 7 && full.retry_delay_ms == 125 &&
           full.clear_cookie_file && !full.verbose && full.debug_header;
}

} // namespace

extern "C" kurlyk::core::NetworkWorker* get_net_worker_a();
extern "C" kurlyk::core::NetworkWorker* get_net_worker_b();

int main() {
    if (!check_request_aggregate()) {
        std::cerr << "HttpRequest v1.1.1 positional initializer changed meaning\n";
        return 1;
    }
	auto* NetWork_a = get_net_worker_a();
	auto* NetWork_b = get_net_worker_b();
	
	std::cout 	<< "NetworkWorker A address: " << static_cast<const void*>(NetWork_a) 
				<< "	NetworkWorker B address: " << static_cast<const void*>(NetWork_b) 
				<< std::endl;
				
	if (NetWork_a != NetWork_b) {
		std::cout << "There are 2 different NetworkWorker instances!" << std::endl;
		return 1;
	}
	
	std::cout << "There's only NetworkWorker, singlton works correctly" << std::endl;
	return 0;
}
