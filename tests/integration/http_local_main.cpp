#define KURLYK_AUTO_INIT 0
#include <kurlyk.hpp>
#include <server_http.hpp>

#ifdef KURLYK_TEST_PROVE_PINNED_CURL
#include <openssl/crypto.h>
#include <windows.h>
#ifdef LIBRESSL_VERSION_NUMBER
#error "curl-for-win LibreSSL headers shadowed the linked OpenSSL provider"
#endif
#endif

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <future>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>

namespace {

using HttpServer = SimpleWeb::Server<SimpleWeb::HTTP>;

void require(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << message << std::endl;
        std::exit(1);
    }
}

std::string make_response(long status, const std::string& reason, const std::string& body) {
    std::ostringstream out;
    out << "HTTP/1.1 " << status << ' ' << reason << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Content-Type: text/plain\r\n"
        << "Connection: close\r\n\r\n"
        << body;
    return out.str();
}

std::string make_head_response(long status, const std::string& reason, std::size_t content_length) {
    std::ostringstream out;
    out << "HTTP/1.1 " << status << ' ' << reason << "\r\n"
        << "Content-Length: " << content_length << "\r\n"
        << "Content-Type: text/plain\r\n"
        << "Connection: close\r\n\r\n";
    return out.str();
}

std::string header_value(const std::shared_ptr<HttpServer::Request>& request, const std::string& key) {
    auto it = request->header.find(key);
    return it == request->header.end() ? std::string() : it->second;
}

void set_test_environment(const char* name, const char* value) {
#ifdef _WIN32
    require(_putenv_s(name, value) == 0, "cannot set proxy environment for test");
#else
    require(setenv(name, value, 1) == 0, "cannot set proxy environment for test");
#endif
}

void check_direct_connection(const std::string& host, const std::atomic<unsigned>& origin_requests) {
    std::atomic<unsigned> proxy_requests{0};
    HttpServer proxy;
    proxy.config.address = "127.0.0.1";
    proxy.config.port = 0;
    proxy.config.thread_pool_size = 1;
    proxy.default_resource["GET"] = [&proxy_requests](std::shared_ptr<HttpServer::Response> response,
            std::shared_ptr<HttpServer::Request>) {
        ++proxy_requests;
        *response << make_response(200, "OK", "proxy");
    };
    std::promise<unsigned short> proxy_port;
    auto port = proxy_port.get_future();
    std::thread proxy_thread([&proxy, &proxy_port]() {
        proxy.start([&proxy_port](unsigned short value) { proxy_port.set_value(value); });
    });
    const std::string proxy_address = "http://127.0.0.1:" + std::to_string(port.get());
    set_test_environment("no_proxy", "outside.invalid");
    set_test_environment("NO_PROXY", "outside.invalid");
    set_test_environment("http_proxy", proxy_address.c_str());

    kurlyk::init(true);
    {
        require(!kurlyk::HttpRequest{}.direct_connection, "direct mode must default to false");
        kurlyk::HttpClient client(host);
        client.set_proxy_tunnel(false);
        const auto check_route = [&client, &origin_requests, &proxy_requests](const char* scenario,
                const char* body, unsigned expected_origin, unsigned expected_proxy) {
            const auto response = client.get("/direct-connection", kurlyk::QueryParams(),
                                             kurlyk::Headers()).get();
            std::cout << scenario << " origin=" << origin_requests.load()
                      << " proxy=" << proxy_requests.load() << std::endl;
            require(response && response->ready && response->status_code == 200 && !response->error_code,
                    std::string(scenario) + " did not return HTTP success");
            require(response->content == body && origin_requests == expected_origin &&
                    proxy_requests == expected_proxy, std::string(scenario) + " used the wrong route");
        };

        check_route("environment proxy", "proxy", 0, 1);
        client.set_direct_connection(true);
        check_route("direct despite environment proxy", "origin", 1, 1);
        client.set_direct_connection(false);
        check_route("restored environment proxy", "proxy", 1, 2);

        set_test_environment("http_proxy", "");
        client.set_proxy_server(proxy_address);
        check_route("explicit proxy", "proxy", 1, 3);
        client.set_direct_connection(true);
        check_route("direct despite explicit proxy", "origin", 2, 3);
        client.set_direct_connection(false);
        check_route("restored explicit proxy", "proxy", 2, 4);
    }
    kurlyk::deinit();
    proxy.stop();
    proxy_thread.join();
}

} // namespace

int main(int argc, char** argv) {
    const bool direct_test = argc == 2 && std::string(argv[1]) == "direct-connection";
#ifdef KURLYK_TEST_PROVE_PINNED_CURL
    require(OpenSSL_version_num() == OPENSSL_VERSION_NUMBER,
            "OpenSSL runtime version differs from the headers");
    std::cout << "Linked crypto provider: " << OpenSSL_version(OPENSSL_VERSION) << std::endl;
    require(LIBCURL_VERSION_NUM == 0x081800, "expected curl 8.24.0 headers");
    require(curl_version_info(CURLVERSION_NOW)->version_num == LIBCURL_VERSION_NUM,
            "curl runtime version differs from the headers");
    HMODULE module = GetModuleHandleA("libcurl-x64.dll");
    require(module != nullptr, "the pinned curl DLL is not loaded");
    char path[32768] = {};
    DWORD length = GetModuleFileNameA(module, path, static_cast<DWORD>(sizeof(path)));
    require(length != 0 && length < sizeof(path), "cannot identify the loaded curl DLL");
    std::cout << "Loaded curl DLL: " << path << std::endl;
#endif
    HttpServer server;
    server.config.address = "127.0.0.1";
    server.config.port = 0;
    server.config.thread_pool_size = 1;

    std::atomic<unsigned> origin_requests{0};
    server.resource["^/direct-connection$"]["GET"] = [&origin_requests](
            std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request>) {
        ++origin_requests;
        *response << make_response(200, "OK", "origin");
    };

    server.resource["^/ok$"]["GET"] = [](std::shared_ptr<HttpServer::Response> response,
                                            std::shared_ptr<HttpServer::Request>) {
        *response << make_response(200, "OK", "local-ok");
    };

    server.resource["^/echo$"]["POST"] = [](std::shared_ptr<HttpServer::Response> response,
                                             std::shared_ptr<HttpServer::Request> request) {
        const std::string body = request->content.string();
        *response << make_response(200, "OK", body);
    };

    server.resource["^/query$"]["GET"] = [](std::shared_ptr<HttpServer::Response> response,
                                             std::shared_ptr<HttpServer::Request> request) {
        *response << make_response(200, "OK", request->query_string);
    };

    server.resource["^/headers$"]["GET"] = [](std::shared_ptr<HttpServer::Response> response,
                                               std::shared_ptr<HttpServer::Request> request) {
        *response << make_response(200, "OK", header_value(request, "X-Kurlyk-Test"));
    };

    server.resource["^/head$"]["GET"] = [](std::shared_ptr<HttpServer::Response> response,
                                            std::shared_ptr<HttpServer::Request>) {
        *response << make_response(200, "OK", "head-body");
    };
    server.resource["^/head$"]["HEAD"] = [](std::shared_ptr<HttpServer::Response> response,
                                             std::shared_ptr<HttpServer::Request>) {
        *response << make_head_response(200, "OK", std::string("head-body").size());
    };

    server.resource["^/missing$"]["GET"] = [](std::shared_ptr<HttpServer::Response> response,
                                               std::shared_ptr<HttpServer::Request>) {
        *response << make_response(404, "Not Found", "missing");
    };

    server.resource["^/redirect$"]["GET"] = [](std::shared_ptr<HttpServer::Response> response,
                                                std::shared_ptr<HttpServer::Request>) {
        *response << "HTTP/1.1 302 Found\r\n"
                  << "Location: /ok\r\n"
                  << "Content-Length: 0\r\n"
                  << "Connection: close\r\n\r\n";
    };

    std::promise<unsigned short> port_promise;
    auto port_future = port_promise.get_future();
    std::thread server_thread([&server, &port_promise]() {
        server.start([&port_promise](unsigned short port) {
            try {
                port_promise.set_value(port);
            } catch (...) {
            }
        });
    });

    const unsigned short port = port_future.get();
    const std::string host = "http://127.0.0.1:" + std::to_string(port);
    if (direct_test) {
        check_direct_connection(host, origin_requests);
        server.stop();
        server_thread.join();
        return 0;
    }

    kurlyk::init(true);
    {
        kurlyk::HttpClient client(host);

        auto ok = client.get("/ok", kurlyk::QueryParams(), kurlyk::Headers()).get();
        require(ok && ok->ready, "GET /ok returned no final response");
        require(ok->status_code == 200, "GET /ok returned unexpected status");
        require(!ok->error_code, "GET /ok returned unexpected error_code");
        require(ok->content == "local-ok", "GET /ok returned unexpected body");

        auto post = client.post("/echo", kurlyk::QueryParams(), kurlyk::Headers(), "post-body").get();
        require(post && post->ready, "POST /echo returned no final response");
        require(post->status_code == 200, "POST /echo returned unexpected status");
        require(post->content == "post-body", "POST /echo did not echo request body");

        auto query = client.get("/query", kurlyk::QueryParams{{"q", "hello world"}, {"page", "1"}}, kurlyk::Headers()).get();
        require(query && query->ready, "GET /query returned no final response");
        require(query->status_code == 200, "GET /query returned unexpected status");
        require(query->content.find("q=hello%20world") != std::string::npos,
                "GET /query did not receive percent-encoded query parameter");
        require(query->content.find("page=1") != std::string::npos,
                "GET /query did not receive page query parameter");

        auto headers = client.get("/headers", kurlyk::QueryParams(),
            kurlyk::Headers{{"X-Kurlyk-Test", "header-ok"}}).get();
        require(headers && headers->ready, "GET /headers returned no final response");
        require(headers->status_code == 200, "GET /headers returned unexpected status");
        require(headers->content == "header-ok", "GET /headers did not forward custom header");

        client.set_head_only(true);
        auto head = client.get("/head", kurlyk::QueryParams(), kurlyk::Headers()).get();
        require(head && head->ready, "head-only request returned no final response");
        require(head->status_code == 200, "head-only request returned unexpected status");
        require(head->content.empty(), "head-only request should not return a body");
        client.set_head_only(false);

        auto missing = client.get("/missing", kurlyk::QueryParams(), kurlyk::Headers()).get();
        require(missing && missing->ready, "GET /missing returned no final response");
        require(missing->status_code == 404, "GET /missing returned unexpected status");
        require(static_cast<bool>(missing->error_code), "GET /missing should set an HTTP error_code");

        auto redirect = client.get("/redirect", kurlyk::QueryParams(), kurlyk::Headers()).get();
        require(redirect && redirect->ready, "GET /redirect returned no final response");
        require(redirect->status_code == 200, "GET /redirect did not follow redirect to /ok");
        require(redirect->content == "local-ok", "GET /redirect returned unexpected body");
    }
    kurlyk::deinit();

    server.stop();
    server_thread.join();

    std::cout << "Local HTTP integration test passed" << std::endl;
    return 0;
}
