#pragma once
#ifndef KURLYK_HEADER_KURLYK_HTTP_UTILS_HPP_INCLUDED
#define KURLYK_HEADER_KURLYK_HTTP_UTILS_HPP_INCLUDED

/// \file utils.hpp
/// \brief Contains utility functions for handling HTTP requests, rate limiting, and request cancellation.
/// \details These helpers are defined `inline` so including this header in multiple translation units
///          does not violate the One Definition Rule.

namespace kurlyk {

    /// \brief Creates a RAII rate-limit handle with specified parameters.
    /// \param requests_per_period Maximum number of requests allowed within the specified period.
    /// \param period_ms Time period in milliseconds for the rate limit.
    /// \param sequential When true, no other request sharing this limit may start until
    ///        the current request (including all its retries) has finished.
    /// \return Handle for the created rate limit.
    inline HttpRateLimitHandlePtr create_rate_limit(long requests_per_period, long period_ms, bool sequential = false) {
        return HttpRequestManager::get_instance().create_rate_limit(requests_per_period, period_ms, sequential);
    }

    /// \brief Creates a RAII rate-limit based on Requests Per Minute (RPM).
    /// \param requests_per_minute Maximum number of requests allowed per minute.
    /// \param sequential When true, no other request sharing this limit may start until
    ///        the current request (including all its retries) has finished.
    /// \return Handle for the created rate limit.
    inline HttpRateLimitHandlePtr create_rate_limit_rpm(long requests_per_minute, bool sequential = false) {
        long period_ms = 60000; // 1 minute in milliseconds
        return HttpRequestManager::get_instance().create_rate_limit(requests_per_minute, period_ms, sequential);
    }

    /// \brief Creates a RAII rate-limit based on Requests Per Second (RPS).
    /// \param requests_per_second Maximum number of requests allowed per second.
    /// \param sequential When true, no other request sharing this limit may start until
    ///        the current request (including all its retries) has finished.
    /// \return Handle for the created rate limit.
    inline HttpRateLimitHandlePtr create_rate_limit_rps(long requests_per_second, bool sequential = false) {
        long period_ms = 1000; // 1 second in milliseconds
        return HttpRequestManager::get_instance().create_rate_limit(requests_per_second, period_ms, sequential);
    }

    /// \brief Returns a manager-owned rate-limit handle by ID.
    /// \note Returns empty if the manager-owned handle was already released.
    inline HttpRateLimitHandlePtr get_rate_limit(long limit_id) {
        return HttpRequestManager::get_instance().get_rate_limit(limit_id);
    }

    /// \brief Releases manager-owned rate-limit handle by ID.
    /// \note Physical limit data may remain alive while requests still hold handles.
    /// \param limit_id The unique identifier of the rate limit to be removed.
    /// \return True if the rate limit was successfully removed, or false if the rate limit ID was not found.
    inline bool remove_limit(long limit_id) {
        return HttpRequestManager::get_instance().remove_limit(limit_id);
    }

    /// \brief Releases manager-owned rate-limit handle.
    /// \note Physical limit data may remain alive while requests still hold handles.
    /// \return True if the rate limit was successfully removed, or false if the rate limit ID was not found.
    inline bool remove_limit(const HttpRateLimitHandlePtr& limit) {
        return HttpRequestManager::get_instance().remove_limit(limit);
    }

    /// \brief Generates a new unique request ID.
    /// \return A new unique request ID.
    inline uint64_t generate_request_id() {
        return HttpRequestManager::get_instance().generate_request_id();
    }

    /// \brief Generates a new group ID.
    /// \return A new group ID.
    inline uint64_t generate_group_id() {
        return HttpRequestManager::get_instance().generate_group_id();
    }

    /// \brief Sets the maximum number of requests accepted into the global pending queue.
    /// \param max_pending_requests Queue limit, or `0` to keep the queue unbounded.
    inline void set_max_pending_requests(std::size_t max_pending_requests) {
        HttpRequestManager::get_instance().set_max_pending_requests(max_pending_requests);
    }

    /// \brief Returns the current global pending queue limit.
    /// \return Configured queue limit, or `0` if the queue is unbounded.
    inline std::size_t max_pending_requests() {
        return HttpRequestManager::get_instance().max_pending_requests();
    }

    /// \brief Cancels a request by its unique identifier.
    /// \param request_id The unique identifier of the request to cancel.
    /// \param callback An optional callback function to execute after cancellation.
    inline void cancel_request_by_id(uint64_t request_id, std::function<void()> callback) {
        HttpRequestManager::get_instance().cancel_request_by_id(request_id, std::move(callback));
        ::kurlyk::core::NetworkWorker::get_instance().notify();
    }

    /// \brief Cancels a request by its unique identifier and returns a future.
    /// \param request_id The unique identifier of the request to cancel.
    /// \return A `std::future<void>` that becomes ready when the cancellation process is complete.
    inline std::future<void> cancel_request_by_id(uint64_t request_id) {
        auto promise = std::make_shared<std::promise<void>>();
        auto future = promise->get_future();
        HttpRequestManager::get_instance().cancel_request_by_id(request_id, [promise](){
            try {
                promise->set_value();
            } catch (const std::future_error& e) {
                if (e.code() == std::make_error_condition(std::future_errc::promise_already_satisfied)) {
                    KURLYK_HANDLE_ERROR(e, "Promise already satisfied in HttpClient::request callback");
                } else {
                    KURLYK_HANDLE_ERROR(e, "Future error in HttpClient::request callback");
                }
            } catch (const std::exception& e) {
                KURLYK_HANDLE_ERROR(e, "Unhandled exception in HttpClient::request callback");
            } catch (...) {
                // Unknown fatal error in request callback
            }
        });
        ::kurlyk::core::NetworkWorker::get_instance().notify();
        return future;
    }

    /// \brief Cancels all requests with the specified group ID.
    /// \param group_id The group identifier of requests to cancel.
    /// \param callback An optional callback function to execute after cancellation.
    inline void cancel_requests_by_group_id(uint64_t group_id, std::function<void()> callback) {
        HttpRequestManager::get_instance().cancel_requests_by_group_id(group_id, std::move(callback));
        ::kurlyk::core::NetworkWorker::get_instance().notify();
    }

    /// \brief Cancels all requests with the specified group ID and returns a future.
    /// \param group_id The group identifier of requests to cancel.
    /// \return A `std::future<void>` that becomes ready when the cancellation process is complete.
    inline std::future<void> cancel_requests_by_group_id(uint64_t group_id) {
        auto promise = std::make_shared<std::promise<void>>();
        auto future = promise->get_future();
        HttpRequestManager::get_instance().cancel_requests_by_group_id(group_id, [promise](){
            try {
                promise->set_value();
            } catch (const std::future_error& e) {
                if (e.code() == std::make_error_condition(std::future_errc::promise_already_satisfied)) {
                    KURLYK_HANDLE_ERROR(e, "Promise already satisfied in HttpClient::request callback");
                } else {
                    KURLYK_HANDLE_ERROR(e, "Future error in HttpClient::request callback");
                }
            } catch (const std::exception& e) {
                KURLYK_HANDLE_ERROR(e, "Unhandled exception in HttpClient::request callback");
            } catch (...) {
                // Unknown fatal error in request callback
            }
        });
        ::kurlyk::core::NetworkWorker::get_instance().notify();
        return future;
    }

    /// \brief Creates a ready HTTP response describing a synchronous submission rejection.
    /// \param submit_result Submission result containing the rejection error code.
    /// \return A ready HttpResponsePtr describing the rejection.
    inline HttpResponsePtr make_submit_error_response(const SubmitResult& submit_result) {
#       if __cplusplus >= 201402L
        auto response = std::make_unique<HttpResponse>();
#       else
        auto response = std::unique_ptr<HttpResponse>(new HttpResponse());
#       endif
        response->ready = true;
        response->status_code = 0;
        response->error_code = submit_result.error_code;
        response->error_message = submit_result.error_code.message();
        return response;
    }

    /// \brief Safely sets an HTTP response on the provided promise.
    /// \param promise Promise that receives the ready response.
    /// \param response Completed HTTP response to forward to the caller.
    inline void safe_set_response(
            std::shared_ptr<std::promise<HttpResponsePtr>> promise,
            HttpResponsePtr response) {
        if (!response || !response->ready) return;
        try {
            promise->set_value(std::move(response));
        } catch (const std::future_error& e) {
            if (e.code() == std::make_error_condition(std::future_errc::promise_already_satisfied)) {
                KURLYK_HANDLE_ERROR(e, "Promise already satisfied in HttpClient::request callback");
            } else {
                KURLYK_HANDLE_ERROR(e, "Future error in HttpClient::request callback");
            }
        } catch (const std::exception& e) {
            KURLYK_HANDLE_ERROR(e, "Unhandled exception in HttpClient::request callback");
        } catch (...) {
            // Unknown fatal error in request callback
        }
    }

    /// \brief Attempts to submit an HTTP request and reports the admission result.
    /// \param request_ptr The HTTP request object with the request details.
    /// \param callback The callback function to be called upon request completion.
    /// \return SubmitResult describing whether the request was accepted into the queue.
    inline SubmitResult submit_http_request(
            std::unique_ptr<HttpRequest> request_ptr,
            HttpResponseCallback callback) {
        SubmitResult submit_result = HttpRequestManager::get_instance().submit_request(
            std::move(request_ptr), std::move(callback));
        if (submit_result) {
            ::kurlyk::core::NetworkWorker::get_instance().notify();
        }
        return submit_result;
    }

    namespace detail {
        inline SubmitResult submit_http_future_request(
                std::unique_ptr<HttpRequest> request,
                const std::shared_ptr<std::promise<HttpResponsePtr>>& promise) {
            auto result = HttpRequestManager::get_instance().submit_request_impl(
                std::move(request), nullptr, promise);
            if (result) {
                core::NetworkWorker::get_instance().notify();
            }
            return result;
        }
    }

    /// \brief Sends an HTTP request with callback.
    /// \param request_ptr The HTTP request object with the request details.
    /// \param callback The callback function to be called upon request completion.
    /// \return True if the request was successfully added to the manager, false otherwise.
    inline bool http_request(
            std::unique_ptr<HttpRequest> request_ptr,
            HttpResponseCallback callback) {
        return submit_http_request(std::move(request_ptr), std::move(callback)).accepted;
    }

    /// \brief Sends an HTTP request asynchronously and returns a future with the response.
    /// \param request_ptr The HTTP request object with the request details.
    /// \return A future containing the HttpResponsePtr with the response details.
    inline std::future<HttpResponsePtr> http_request(
            std::unique_ptr<HttpRequest> request_ptr) {

        auto promise = std::make_shared<std::promise<HttpResponsePtr>>();
        auto future = promise->get_future();

        const SubmitResult submit_result = detail::submit_http_future_request(std::move(request_ptr), promise);
        if (!submit_result) {
            safe_set_response(promise, make_submit_error_response(submit_result));
        }

        return future;
    }

    /// \brief Sends an HTTP request with detailed parameters and a callback.
    /// \param method HTTP method (e.g., "GET", "POST").
    /// \param url The full request URL.
    /// \param query Query parameters for the request.
    /// \param headers HTTP headers to include.
    /// \param content The body content for POST requests.
    /// \param callback Callback function to be executed upon request completion.
    /// \return The unique identifier of the HTTP request if successfully added, or 0 on failure.
    inline uint64_t http_request(
            const std::string &method,
            const std::string &url,
            const QueryParams &query,
            const Headers &headers,
            const std::string &content,
            HttpResponseCallback callback) {
#       if __cplusplus >= 201402L
        auto request_ptr = std::make_unique<HttpRequest>();
#       else
        auto request_ptr = std::unique_ptr<HttpRequest>(new HttpRequest());
#       endif

        const uint64_t request_id = HttpRequestManager::get_instance().generate_request_id();
        request_ptr->request_id = request_id;
        request_ptr->set_url(url, query);
        request_ptr->method  = method;
        request_ptr->headers = headers;
        request_ptr->content = content;
        if (http_request(std::move(request_ptr), std::move(callback))) return request_id;
        return 0;
    }

    /// \brief Sends an HTTP request with detailed parameters, streaming mode, and a callback.
    /// \param method HTTP method (e.g., "GET", "POST").
    /// \param url Full request URL.
    /// \param query Query parameters for the request.
    /// \param headers HTTP headers to include.
    /// \param content Body content for POST requests.
    /// \param streaming If true, invokes callback for each received body chunk.
    /// \param callback Callback function invoked for chunks and request completion.
    /// \return Unique identifier of the HTTP request if successfully added, or 0 on failure.
    inline uint64_t http_request(
            const std::string &method,
            const std::string &url,
            const QueryParams &query,
            const Headers &headers,
            const std::string &content,
            bool streaming,
            HttpResponseCallback callback) {
#       if __cplusplus >= 201402L
        auto request_ptr = std::make_unique<HttpRequest>();
#       else
        auto request_ptr = std::unique_ptr<HttpRequest>(new HttpRequest());
#       endif

        const uint64_t request_id = HttpRequestManager::get_instance().generate_request_id();
        request_ptr->request_id = request_id;
        request_ptr->set_url(url, query);
        request_ptr->method  = method;
        request_ptr->headers = headers;
        request_ptr->content = content;
        request_ptr->streaming = streaming;
        if (http_request(std::move(request_ptr), std::move(callback))) return request_id;
        return 0;
    }

    /// \brief Sends an HTTP request asynchronously with detailed parameters and returns a future.
    /// \param method HTTP method (e.g., "GET", "POST").
    /// \param url The full request URL.
    /// \param query Query parameters for the request.
    /// \param headers HTTP headers to include.
    /// \param content The body content for POST requests.
    /// \return A pair containing the unique request ID and a future with the response details.
    inline std::pair<uint64_t, std::future<HttpResponsePtr>> http_request(
            const std::string &method,
            const std::string &url,
            const QueryParams &query,
            const Headers &headers,
            const std::string &content) {

#       if __cplusplus >= 201402L
        auto request_ptr = std::make_unique<HttpRequest>();
#       else
        auto request_ptr = std::unique_ptr<HttpRequest>(new HttpRequest());
#       endif

        const uint64_t request_id = HttpRequestManager::get_instance().generate_request_id();
        request_ptr->request_id = request_id;
        request_ptr->set_url(url, query);
        request_ptr->method = method;
        request_ptr->headers = headers;
        request_ptr->content = content;

        return {request_id, http_request(std::move(request_ptr))};
    }

    /// \brief Sends an HTTP request with a specified host, path, and callback.
    /// \param method HTTP method (e.g., "GET", "POST").
    /// \param host Host name or IP address.
    /// \param path URL path for the request.
    /// \param query Query parameters for the request.
    /// \param headers HTTP headers to include.
    /// \param content The body content for POST requests.
    /// \param callback Callback function to be executed upon request completion.
    /// \return The unique identifier of the HTTP request if successfully added, or 0 on failure.
    inline uint64_t http_request(
            const std::string &method,
            const std::string &host,
            const std::string &path,
            const QueryParams &query,
            const Headers &headers,
            const std::string &content,
            HttpResponseCallback callback) {

#       if __cplusplus >= 201402L
        auto request_ptr = std::make_unique<HttpRequest>();
#       else
        auto request_ptr = std::unique_ptr<HttpRequest>(new HttpRequest());
#       endif

        const uint64_t request_id = HttpRequestManager::get_instance().generate_request_id();
        request_ptr->request_id = request_id;
        request_ptr->set_url(host, path, query);
        request_ptr->method  = method;
        request_ptr->headers = headers;
        request_ptr->content = content;
        if (http_request(std::move(request_ptr), std::move(callback))) return request_id;
        return 0;
    }

    /// \brief Sends an HTTP request with host/path parameters, streaming mode, and a callback.
    /// \param method HTTP method (e.g., "GET", "POST").
    /// \param host Host name or IP address.
    /// \param path URL path for the request.
    /// \param query Query parameters for the request.
    /// \param headers HTTP headers to include.
    /// \param content Body content for POST requests.
    /// \param streaming If true, invokes callback for each received body chunk.
    /// \param callback Callback function invoked for chunks and request completion.
    /// \return Unique identifier of the HTTP request if successfully added, or 0 on failure.
    inline uint64_t http_request(
            const std::string &method,
            const std::string &host,
            const std::string &path,
            const QueryParams &query,
            const Headers &headers,
            const std::string &content,
            bool streaming,
            HttpResponseCallback callback) {

#       if __cplusplus >= 201402L
        auto request_ptr = std::make_unique<HttpRequest>();
#       else
        auto request_ptr = std::unique_ptr<HttpRequest>(new HttpRequest());
#       endif

        const uint64_t request_id = HttpRequestManager::get_instance().generate_request_id();
        request_ptr->request_id = request_id;
        request_ptr->set_url(host, path, query);
        request_ptr->method  = method;
        request_ptr->headers = headers;
        request_ptr->content = content;
        request_ptr->streaming = streaming;
        if (http_request(std::move(request_ptr), std::move(callback))) return request_id;
        return 0;
    }

    /// \brief Sends an asynchronous HTTP GET request with a callback.
    /// \param url The full request URL.
    /// \param query Query parameters for the GET request.
    /// \param headers HTTP headers to include.
    /// \param callback Callback function to be executed upon request completion.
    /// \return The unique identifier of the HTTP request if successfully added, or 0 on failure.
    inline uint64_t http_get(
            const std::string &url,
            const QueryParams& query,
            const Headers& headers,
            HttpResponseCallback callback) {
        return http_request("GET", url, query, headers, std::string(), std::move(callback));
    }

    /// \brief Sends an asynchronous HTTP GET request with streaming callbacks.
    /// \param url Full request URL.
    /// \param query Query parameters for the GET request.
    /// \param headers HTTP headers to include.
    /// \param streaming If true, invokes callback for each received body chunk.
    /// \param callback Callback function invoked for chunks and request completion.
    /// \return Unique identifier of the HTTP request if successfully added, or 0 on failure.
    inline uint64_t http_get(
            const std::string &url,
            const QueryParams& query,
            const Headers& headers,
            bool streaming,
            HttpResponseCallback callback) {
        return http_request("GET", url, query, headers, std::string(), streaming, std::move(callback));
    }

    /// \brief Sends an asynchronous HTTP GET request and returns a future with the response.
    /// \param url The full request URL.
    /// \param query Query parameters for the GET request.
    /// \param headers HTTP headers to include.
    /// \return A pair containing the unique request ID and a future with the response details.
    inline std::pair<uint64_t, std::future<HttpResponsePtr>> http_get(
            const std::string& url,
            const QueryParams& query,
            const Headers& headers) {

#       if __cplusplus >= 201402L
        auto request_ptr = std::make_unique<HttpRequest>();
#       else
        auto request_ptr = std::unique_ptr<HttpRequest>(new HttpRequest());
#       endif

        const uint64_t request_id = HttpRequestManager::get_instance().generate_request_id();
        request_ptr->request_id = request_id;
        request_ptr->set_url(url, query);
        request_ptr->method = "GET";
        request_ptr->headers = headers;

        return {request_id, http_request(std::move(request_ptr))};
    }

    /// \brief Sends an asynchronous HTTP POST request with a callback.
    /// \param url The full request URL.
    /// \param query Query parameters for the POST request.
    /// \param headers HTTP headers to include.
    /// \param content The body content for the POST request.
    /// \param callback Callback function to be executed upon request completion.
    /// \return The unique identifier of the HTTP request if successfully added, or 0 on failure.
    inline uint64_t http_post(
            const std::string &url,
            const QueryParams& query,
            const Headers& headers,
            const std::string& content,
            HttpResponseCallback callback) {
        return http_request("POST", url, query, headers, content, std::move(callback));
    }

    /// \brief Sends an asynchronous HTTP POST request with streaming callbacks.
    /// \param url Full request URL.
    /// \param query Query parameters for the POST request.
    /// \param headers HTTP headers to include.
    /// \param content Body content for the POST request.
    /// \param streaming If true, invokes callback for each received body chunk.
    /// \param callback Callback function invoked for chunks and request completion.
    /// \return Unique identifier of the HTTP request if successfully added, or 0 on failure.
    inline uint64_t http_post(
            const std::string &url,
            const QueryParams& query,
            const Headers& headers,
            const std::string& content,
            bool streaming,
            HttpResponseCallback callback) {
        return http_request("POST", url, query, headers, content, streaming, std::move(callback));
    }

    /// \brief Sends an asynchronous HTTP POST request and returns a future with the response.
    /// \param url The full request URL.
    /// \param query Query parameters for the POST request.
    /// \param headers HTTP headers to include.
    /// \param content The body content for the POST request.
    /// \return A pair containing the unique request ID and a future with the response details.
    inline std::pair<uint64_t, std::future<HttpResponsePtr>> http_post(
            const std::string& url,
            const QueryParams& query,
            const Headers& headers,
            const std::string& content) {

#       if __cplusplus >= 201402L
        auto request_ptr = std::make_unique<HttpRequest>();
#       else
        auto request_ptr = std::unique_ptr<HttpRequest>(new HttpRequest());
#       endif

        const uint64_t request_id = HttpRequestManager::get_instance().generate_request_id();
        request_ptr->request_id = request_id;
        request_ptr->set_url(url, query);
        request_ptr->method = "POST";
        request_ptr->headers = headers;
        request_ptr->content = content;

        return {request_id, http_request(std::move(request_ptr))};
    }

} // namespace kurlyk

#endif // KURLYK_HEADER_KURLYK_HTTP_UTILS_HPP_INCLUDED
