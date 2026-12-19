#pragma once
#ifndef KURLYK_HEADER_KURLYK_HTTP_HTTP_REQUEST_MANAGER_HTTP_REQUEST_CONTEXT_HPP_INCLUDED
#define KURLYK_HEADER_KURLYK_HTTP_HTTP_REQUEST_MANAGER_HTTP_REQUEST_CONTEXT_HPP_INCLUDED

/// \file HttpRequestContext.hpp
/// \brief Defines the HttpRequestContext class for managing HTTP request context, including retries and timing.

namespace kurlyk {

    /// \class HttpRequestContext
    /// \brief Represents the context of an HTTP request, including the request object, callback function, retry attempts, and timing.
    class HttpRequestContext {
    public:
        using time_point_t = std::chrono::steady_clock::time_point;

        std::unique_ptr<HttpRequest> request;       ///< The HTTP request associated with this context.
        HttpResponseCallback         callback;      ///< Callback function to be invoked when the request completes.
        long                         retry_attempt = 0; ///< Number of retry attempts made for this request.
        time_point_t                 start_time;    ///< Time when the request was initially created or last retried.
        uint64_t                     in_flight_token = 0; ///< Token for sequential rate-limit tracking.
        std::function<void()>        on_admission_release; ///< Releases the network admission slot before the final callback.
        std::function<void()>        on_complete;   ///< Callback invoked once when the request finishes (including retries).
        std::function<void()>        on_group_complete; ///< Callback invoked after the final user callback for the group.
        std::atomic<bool>            complete_called{false};  ///< True after completion callbacks have been claimed for invocation.
        std::atomic<bool>            admission_release_called{false}; ///< True after the admission slot has been released.

        /// \brief Constructs a HttpRequestContext with the specified request and callback.
        /// \param request_ptr A unique pointer to the HTTP request object.
        /// \param callback Callback function to be invoked upon request completion.
        HttpRequestContext(
            std::unique_ptr<HttpRequest> request_ptr,
            HttpResponseCallback callback)
            : request(std::move(request_ptr)),
              callback(std::move(callback)),
              retry_attempt(0),
              in_flight_token(0),
              complete_called(false),
              admission_release_called(false) {
        }

        HttpRequestContext() = default;

        /// \brief Invokes the response callback and reports callback exceptions.
        /// \param response Response passed to the callback.
        void invoke_callback(HttpResponsePtr response) noexcept {
            if (!callback) return;

            try {
                callback(std::move(response));
            } catch (...) {
                report_callback_exception(
                    std::current_exception(),
                    "Unhandled exception in HttpRequestContext response callback");
            }
        }

        /// \brief Claims the terminal result once, including the user callback.
        /// \param response Final response passed to the callback or future.
        void invoke_final_callback(HttpResponsePtr response) noexcept {
            if (complete_called.exchange(true)) return;
            release_admission();
            if (!m_settle_future) invoke_callback(std::move(response));
            finish(std::move(response));
        }

        /// \brief Invokes completion callbacks exactly once. Thread-safe and idempotent.
        void complete() noexcept {
            if (!complete_called.exchange(true)) {
                release_admission();
                finish(nullptr);
            }
        }

    private:
        friend class HttpRequestManager;
        friend class HttpRequestHandler;
        friend class HttpBatchRequestHandler;

        std::function<void(HttpResponsePtr)> m_settle_future;
        // A pending or retry-waiting request always owns an empty response.
        // Cancellation and shutdown never need to allocate one after removal.
        HttpResponsePtr m_next_response{new HttpResponse()};

        void release_admission() noexcept {
            if (admission_release_called.exchange(true)) return;
            try {
                if (on_admission_release) on_admission_release();
            } catch (...) {
                report_callback_exception(
                    std::current_exception(),
                    "Exception in HttpRequestContext admission release callback");
            }
        }

        void finish_unstarted(long status, std::error_code error) noexcept {
            m_next_response->status_code = status;
            m_next_response->error_code = error;
            m_next_response->ready = true;
            invoke_final_callback(std::move(m_next_response));
        }

        void finish(HttpResponsePtr response) noexcept {
            try {
                if (on_complete) {
                    on_complete();
                }
            } catch (...) {
                report_callback_exception(
                    std::current_exception(),
                    "Exception in HttpRequestContext completion callback");
            }

            try {
                if (m_settle_future) {
                    m_settle_future(std::move(response));
                } else if (on_group_complete) {
                    on_group_complete();
                }
            } catch (...) {
                report_callback_exception(
                    std::current_exception(),
                    "Exception in HttpRequestContext group completion callback");
            }
        }

        static void report_callback_exception(
                std::exception_ptr exception,
                const char* message) noexcept {
            try {
                KURLYK_HANDLE_ERROR(exception, message);
            } catch (...) {
                // Error reporting must not interrupt request cleanup.
            }
        }
    }; // HttpRequestContext

} // namespace kurlyk

#endif // KURLYK_HEADER_KURLYK_HTTP_HTTP_REQUEST_MANAGER_HTTP_REQUEST_CONTEXT_HPP_INCLUDED
