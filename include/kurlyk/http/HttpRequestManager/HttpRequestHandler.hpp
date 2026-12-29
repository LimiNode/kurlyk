#pragma once
#ifndef KURLYK_HEADER_KURLYK_HTTP_HTTP_REQUEST_MANAGER_HTTP_REQUEST_HANDLER_HPP_INCLUDED
#define KURLYK_HEADER_KURLYK_HTTP_HTTP_REQUEST_MANAGER_HTTP_REQUEST_HANDLER_HPP_INCLUDED

/// \file HttpRequestHandler.hpp
/// \brief Defines the HttpRequestHandler class for managing asynchronous HTTP requests.

#include "receive_memory.hpp"

namespace kurlyk {

    /// \class HttpRequestHandler
    /// \brief Manages asynchronous HTTP requests, including handling responses, retries, and error processing.
    class HttpRequestHandler {
    public:

        /// \brief Constructs an HttpRequestHandler with the specified request context.
        /// \param context Unique pointer to the HttpRequestContext object.
        explicit HttpRequestHandler(std::unique_ptr<HttpRequestContext>&& context)
            : m_storage(context && context->request ? context->request->max_receive_memory_bytes : 0),
              m_response(context ? std::move(context->m_next_response) : nullptr),
              m_request_context(std::move(context)) {
            std::fill(m_error_buffer, m_error_buffer + CURL_ERROR_SIZE, '\0');
            try {
                init_curl();
            } catch (...) {
                // Leave the context available to the batch's setup-failure path.
                cleanup_curl();
            }
        }

        /// \brief Destructor for HttpRequestHandler, handling cleanup of CURL and headers.
        ///
        /// If the callback has not been called yet, this indicates the request was incomplete,
        /// and an error response is passed to the callback.
        ~HttpRequestHandler() {
            cleanup_curl();
            if (!m_callback_called && m_response && m_request_context) {
                abort_request(utils::ClientError::AbortedDuringDestruction);
            }
        }

        /// \brief Processes body data received from server and appends it to response content.
        static size_t write_http_response_body(char* data, size_t size, size_t nmemb, void* userdata) noexcept {
            auto* handler = static_cast<HttpRequestHandler*>(userdata);
            const size_t max_size = (std::numeric_limits<size_t>::max)();
            if (size != 0 && nmemb > max_size / size) {
                if (handler) handler->m_receive_error = utils::make_error_code(utils::ClientError::ResponseTooLarge);
                return 0;
            }
            const size_t total_size = size * nmemb;
            if (!handler) return total_size;
            if (!data || !total_size || handler->m_receive_error || !handler->m_response ||
                !handler->m_request_context || !handler->m_request_context->request) return 0;
            try {
                return handler->write_response_body(data, total_size);
            } catch (...) {
                handler->m_receive_error = std::make_error_code(std::errc::not_enough_memory);
                return 0;
            }
        }

        /// \brief Parses and stores response headers in the Headers container.
        static size_t parse_http_response_header(char* buffer, size_t size, size_t nitems, void* userdata) noexcept {
            if (!buffer || !userdata || !size || nitems > (std::numeric_limits<size_t>::max)() / size) return 0;
            const size_t bytes = size * nitems;
            try {
                insert_header(*static_cast<Headers*>(userdata), buffer, bytes);
                return bytes;
            } catch (...) {
                return 0;
            }
        }

        /// \brief Processes a CURL message and determines if a callback should be invoked.
        bool handle_curl_message(CURLMsg* message) {
            if (!m_response || !m_request_context || !m_request_context->request) return true;

            prepare_delivery();
            curl_easy_getinfo(m_curl, CURLINFO_RESPONSE_CODE, &m_response->status_code);

            // If a timeout occurred, override the HTTP response code.
            if (message->data.result == CURLE_OPERATION_TIMEDOUT) {
                m_response->status_code = 499; // Client Closed Request
            }

            if (m_response->status_code == 0 &&
                message->data.result != CURLE_OK) {
                m_response->status_code = 451; // Unavailable For Legal Reasons
            }

            if (m_receive_error) {
                m_response->error_code = m_receive_error;
            } else if (message->data.result != CURLE_OK) {
                m_response->error_code = utils::make_error_code(message->data.result);
            } else if (m_response->status_code >= 400) {
                m_response->error_code = utils::make_http_error(m_response->status_code);
            } else {
                m_response->error_code = {};
            }

            const auto& valid_statuses = m_request_context->request->valid_statuses;
            long retry_attempts = m_request_context->request->retry_attempts;
            long& retry_attempt = m_request_context->retry_attempt;
            ++retry_attempt;

            m_response->retry_attempt = retry_attempt;
            const bool has_curl_error = message->data.result != CURLE_OK;
            const bool has_valid_status = valid_statuses.count(m_response->status_code) > 0;
            bool should_retry =
                retry_attempts &&
                (has_curl_error || !has_valid_status) &&
                retry_attempt < retry_attempts &&
                !m_receive_error &&
                !m_has_stream_chunk;

            if (should_retry) {
                try {
                    // Retain a terminal response before handing the attempt to the user.
                    m_request_context->m_next_response.reset(new HttpResponse());
                    m_request_context->start_time = std::chrono::steady_clock::now();
                } catch (...) {
                    m_response->error_code = std::make_error_code(std::errc::not_enough_memory);
                    should_retry = false;
                }
            }
            if (!should_retry) fill_response_timings();
            publish_attempt(!should_retry);
            return !should_retry;
        }

        /// \brief Retrieves the CURL handle associated with this request.
        /// \return A pointer to the CURL handle used for this request, or nullptr if not initialized.
        CURL* get_curl() noexcept { return m_curl; }

        /// \brief Returns the unique pointer to the HttpRequestContext object.
        /// \return A unique pointer to the HttpRequestContext object associated with this request.
        std::unique_ptr<HttpRequestContext> get_request_context() { return std::move(m_request_context); }

        /// \brief Retrieves the unique ID of the HTTP request.
        /// \return The unique ID of the HTTP request if the context exists, or 0 if no context is set.
        uint64_t get_request_id() { return m_request_context ? m_request_context->request->request_id : 0; }

        /// \brief Returns the admission token used to scope cancellation.
        uint64_t get_in_flight_token() const noexcept {
            return m_request_context ? m_request_context->in_flight_token : 0;
        }

        /// \brief Retrieves the group ID of the HTTP request.
        /// \return The group ID of the HTTP request if the context exists, or 0 if no context is set.
        uint64_t get_group_id() { return m_request_context ? m_request_context->request->group_id : 0; }

        /// \brief Checks whether this request has already received its final callback.
        /// \return True if the request is fully completed (final callback or cancel).
        bool is_done() const noexcept { return m_done; }

        /// \brief Marks the request as done without invoking a callback.
        /// Used when the handler stays in the batch after curl removal (retry extraction).
        void mark_done() noexcept { m_done = true; }

        /// \brief Marks the request as cancelled.
        void cancel() {
            if (!m_callback_called) abort_request(utils::ClientError::CancelledByUser);
        }

    private:
        // Initialize storage before taking ownership of the prepared response.
        detail::HttpReceiveStorage          m_storage;          ///< Active attempt's storage and reservations.
        HttpResponsePtr                     m_response;         ///< Response object.
        std::unique_ptr<HttpRequestContext> m_request_context;  ///< Context for the current request.
        CURL*                               m_curl = nullptr;   ///< CURL handle for the request.
        struct curl_slist*                  m_headers = nullptr; ///< CURL headers list.
        char                                m_error_buffer[CURL_ERROR_SIZE]; ///< Buffer for CURL error messages.
        bool                                m_callback_called = false; ///< Indicates if the callback was called.
        bool                                m_has_stream_chunk = false; ///< Indicates if a streaming body chunk was emitted.
        std::error_code                     m_receive_error; ///< Terminal receive error, never retried.
        bool                                m_done = false; ///< Indicates if the request has received its final callback.
        mutable std::string                 m_ca_file; ///< Cached CA file path.

        /// \brief Frees libcurl resources after setup failure or transfer completion.
        void cleanup_curl() noexcept {
            if (m_curl) curl_easy_cleanup(m_curl);
            m_curl = nullptr;
            curl_slist_free_all(m_headers);
            m_headers = nullptr;
        }

        /// \brief Preserves the accepted prefix when cancelling an incomplete response.
        void abort_request(utils::ClientError reason) noexcept {
            prepare_delivery();
            m_response->error_code = m_receive_error ? m_receive_error : utils::make_error_code(reason);
            m_response->status_code = 499;
            publish_attempt(true);
        }

        /// \brief Materializes a complete response or the prefix allowed by the body byte limit.
        void prepare_delivery() noexcept {
            if (m_storage.enabled() && (!m_receive_error ||
                    m_receive_error == utils::make_error_code(utils::ClientError::ResponseTooLarge))) {
                try {
                    if (!m_storage.deliver(*m_response)) reject_memory();
                } catch (...) {
                    m_receive_error = std::make_error_code(std::errc::not_enough_memory);
                }
            }
        }

        /// \brief Releases staging exactly at the ownership handoff, including retries and aborts.
        void publish_attempt(bool final) noexcept {
            try {
                if (m_receive_error) m_response->error_message = m_receive_error.message();
                else m_response->error_message.assign(m_error_buffer);
            } catch (...) {
                // A diagnostic allocation must never prevent terminal completion.
            }
            m_response->ready = final;
            m_callback_called = true;
            m_done = final;
            m_storage.release();
            if (!m_request_context) return;
            if (final) m_request_context->invoke_final_callback(std::move(m_response));
            else m_request_context->invoke_callback(std::move(m_response));
        }

        /// \brief Records a terminal receive rejection for either budget.
        size_t reject_memory() noexcept {
            m_receive_error = utils::make_error_code(utils::ClientError::ReceiveMemoryLimitExceeded);
            return 0;
        }

        /// \brief Stores header fields directly when both limits are disabled.
        static void insert_header(Headers& headers, const char* data, size_t bytes) {
            std::string key, value;
            utils::parse_http_header_pair(data, bytes, key, value);
            if (!key.empty()) headers.emplace(std::move(key), std::move(value));
        }

        /// \brief Retains a received header only after successful receive admission.
        static size_t receive_header(char* data, size_t size, size_t count, void* userdata) noexcept {
            auto* handler = static_cast<HttpRequestHandler*>(userdata);
            if (!data || !handler || !handler->m_response || handler->m_receive_error || !size) return 0;
            if (count > (std::numeric_limits<size_t>::max)() / size) return handler->reject_memory();
            const size_t bytes = size * count;
            try {
                if (handler->m_storage.enabled()) {
                    const auto fields = utils::detail::split_http_header_pair(data, bytes);
                    if (!handler->m_storage.append_header(data, fields)) return handler->reject_memory();
                } else {
                    insert_header(handler->m_response->headers, data, bytes);
                }
                return bytes;
            } catch (...) {
                handler->m_receive_error = std::make_error_code(std::errc::not_enough_memory);
                return 0;
            }
        }

        /// \brief Initializes CURL options for the request, setting headers, method, SSL, timeouts, and other parameters.
        void init_curl() {
            if (!m_request_context || !m_request_context->request) return;
            const auto& request = m_request_context->request;
            m_curl = curl_easy_init();
            if (!m_curl) return;
            // Never attach a partially configured handle. In particular, libcurl
            // must not fall back to its default writer or lose our context.
            if ((request->direct_connection && curl_easy_setopt(m_curl, CURLOPT_PROXY, "") != CURLE_OK) ||
                curl_easy_setopt(m_curl, CURLOPT_URL, request->url.c_str()) != CURLE_OK ||
                curl_easy_setopt(m_curl, CURLOPT_NOSIGNAL, 1L) != CURLE_OK ||
                curl_easy_setopt(m_curl, CURLOPT_CUSTOMREQUEST, request->method.c_str()) != CURLE_OK ||
                (request->head_only && curl_easy_setopt(m_curl, CURLOPT_NOBODY, 1L) != CURLE_OK) ||
                curl_easy_setopt(m_curl, CURLOPT_ERRORBUFFER, m_error_buffer) != CURLE_OK ||
                curl_easy_setopt(m_curl, CURLOPT_WRITEFUNCTION, write_http_response_body) != CURLE_OK ||
                curl_easy_setopt(m_curl, CURLOPT_WRITEDATA, this) != CURLE_OK ||
                curl_easy_setopt(m_curl, CURLOPT_HEADERDATA, this) != CURLE_OK ||
                curl_easy_setopt(m_curl, CURLOPT_HEADERFUNCTION, receive_header) != CURLE_OK ||
                curl_easy_setopt(m_curl, CURLOPT_PRIVATE, this) != CURLE_OK) {
                cleanup_curl();
                return;
            }

            // HTTP/2 is a preference. Backends without it can use HTTP/1.1.
            curl_easy_setopt(m_curl, CURLOPT_HTTP_VERSION, static_cast<long>(CURL_HTTP_VERSION_2_0));
            set_ssl_options(*request);
            set_request_options(*request);
        }

        /// \brief Stores received body data and emits a streaming chunk when enabled.
        size_t write_response_body(const char* data, size_t total_size) {
            const size_t limit = m_request_context->request->max_response_body_bytes;
            const size_t received = m_storage.enabled() ? m_storage.body_size() : m_response->content.size();
            if (limit && (received > limit || total_size > limit - received)) {
                m_receive_error = utils::make_error_code(utils::ClientError::ResponseTooLarge);
                return 0; // Abort libcurl before retaining or streaming the rejected chunk.
            }
            if (m_storage.enabled()) {
                if (!m_storage.append_body(data, total_size)) return reject_memory();
            } else {
                m_response->content.append(data, total_size);
            }
            emit_stream_chunk(data, total_size);
            return m_receive_error ? 0 : total_size;
        }

        /// \brief Invokes the response callback with an intermediate body chunk.
        void emit_stream_chunk(const char* data, size_t total_size) {
            if (!m_request_context->request->streaming) return;
            // A streaming future consumes the same body as a callback request.
            // Suppress replay even when no intermediate delivery is needed.
            m_has_stream_chunk = true;
            if (!m_request_context->callback) return;

#           if __cplusplus >= 201402L
            auto chunk = std::make_unique<HttpResponse>();
#           else
            auto chunk = std::unique_ptr<HttpResponse>(new HttpResponse());
#           endif

            if (m_storage.enabled()) {
                if (!m_storage.deliver(*chunk, data, total_size)) {
                    reject_memory();
                    return;
                }
            } else {
                chunk->headers = m_response->headers;
                chunk->content.assign(data, total_size);
            }
            chunk->retry_attempt = m_request_context->retry_attempt + 1;
            chunk->ready = false;
            chunk->stream_chunk = true;
            if (m_curl) {
                curl_easy_getinfo(m_curl, CURLINFO_RESPONSE_CODE, &chunk->status_code);
            }

            m_request_context->invoke_callback(std::move(chunk));
        }
        
        void fill_response_timings() {
            curl_easy_getinfo(m_curl, CURLINFO_NAMELOOKUP_TIME,    &m_response->namelookup_time);
            curl_easy_getinfo(m_curl, CURLINFO_CONNECT_TIME,       &m_response->connect_time);
            curl_easy_getinfo(m_curl, CURLINFO_APPCONNECT_TIME,    &m_response->appconnect_time);
            curl_easy_getinfo(m_curl, CURLINFO_PRETRANSFER_TIME,   &m_response->pretransfer_time);
            curl_easy_getinfo(m_curl, CURLINFO_STARTTRANSFER_TIME, &m_response->starttransfer_time);
            curl_easy_getinfo(m_curl, CURLINFO_TOTAL_TIME,         &m_response->total_time);
        }

        /// \brief Sets SSL options such as cert, key, and CA file.
        void set_ssl_options(const HttpRequest& request) {
            if (!request.cert_file.empty()) {
                curl_easy_setopt(m_curl, CURLOPT_SSLCERT, request.cert_file.c_str());
            }
            if (!request.key_file.empty()) {
                curl_easy_setopt(m_curl, CURLOPT_SSLKEY, request.key_file.c_str());
            }
            if (!request.ca_file.empty()) {
                curl_easy_setopt(m_curl, CURLOPT_CAINFO, request.ca_file.c_str());
            }
#           if defined(_WIN32)
            else {
                curl_easy_setopt(m_curl, CURLOPT_CAINFO, get_ca_file_path());
            }
#           endif
            if (!request.ca_path.empty()) {
                curl_easy_setopt(m_curl, CURLOPT_CAPATH, request.ca_path.c_str());
            }
            curl_easy_setopt(m_curl, CURLOPT_SSLVERSION, CURL_SSLVERSION_MAX_DEFAULT);
        }

        /// \brief Sets general options such as headers, cookies, and proxy.
        void set_request_options(const HttpRequest& request) {
            curl_easy_setopt(m_curl, CURLOPT_FOLLOWLOCATION, request.follow_location);
            curl_easy_setopt(m_curl, CURLOPT_MAXREDIRS, request.max_redirects);
            curl_easy_setopt(m_curl, CURLOPT_AUTOREFERER, request.auto_referer);
            curl_easy_setopt(m_curl, CURLOPT_TIMEOUT, request.timeout);
            curl_easy_setopt(m_curl, CURLOPT_CONNECTTIMEOUT, request.connect_timeout);

            set_custom_headers(request);
            set_proxy_options(request);
            set_cookie_options(request);
            set_request_body(request);
            if (request.use_interface && (request.direct_connection || request.proxy_server.empty())) {
                curl_easy_setopt(m_curl, CURLOPT_INTERFACE, request.interface_name.c_str());
            }
            curl_easy_setopt(m_curl, CURLOPT_VERBOSE, request.verbose);
            curl_easy_setopt(m_curl, CURLOPT_HEADER, request.debug_header);
        }

        /// \brief Appends custom headers to the request if provided.
        void set_custom_headers(const HttpRequest& request) {
            if (!request.user_agent.empty() && request.headers.count("User-Agent") == 0) {
                curl_easy_setopt(m_curl, CURLOPT_USERAGENT, request.user_agent.c_str());
            }
            if (!request.accept_encoding.empty() && request.headers.count("Accept-Encoding") == 0) {
                curl_easy_setopt(m_curl, CURLOPT_ACCEPT_ENCODING, request.accept_encoding.c_str());
            }

            for (const auto& header : request.headers) {
                std::string header_line = header.first + ": " + header.second;
                curl_slist* next = curl_slist_append(m_headers, header_line.c_str());
                if (!next) throw std::bad_alloc();
                m_headers = next;
            }
            if (m_headers) {
                curl_easy_setopt(m_curl, CURLOPT_HTTPHEADER, m_headers);
            }
        }

        /// \brief Configures proxy options if set in the request.
        void set_proxy_options(const HttpRequest& request) {
            if (!request.direct_connection && !request.proxy_server.empty()) {
                curl_easy_setopt(m_curl, CURLOPT_PROXY, request.proxy_server.c_str());
                curl_easy_setopt(m_curl, CURLOPT_PROXYTYPE, to_curl_proxy_type(request.proxy_type));
                curl_easy_setopt(m_curl, CURLOPT_HTTPPROXYTUNNEL, request.proxy_tunnel);
                if (!request.proxy_auth.empty()) {
                    curl_easy_setopt(m_curl, CURLOPT_PROXYUSERPWD, request.proxy_auth.c_str());
                    curl_easy_setopt(m_curl, CURLOPT_PROXYAUTH, CURLAUTH_ANY);
                }
            }
        }

        /// \brief Sets cookie options if cookies are specified in the request.
        void set_cookie_options(const HttpRequest& request) {
            if (!request.cookie.empty() && request.headers.count("Cookie") == 0) {
                curl_easy_setopt(m_curl, CURLOPT_COOKIE, request.cookie.c_str());
            } else if (!request.cookie_file.empty()) {
                curl_easy_setopt(m_curl, CURLOPT_COOKIEFILE, request.cookie_file.c_str());
                curl_easy_setopt(m_curl, CURLOPT_COOKIEJAR, request.cookie_file.c_str());
                if (request.clear_cookie_file) {
                    curl_easy_setopt(m_curl, CURLOPT_COOKIELIST, "ALL");
                }
            }
        }

        /// \brief Sets request body content for applicable HTTP methods.
        void set_request_body(const HttpRequest& request) {
            if (request.head_only) return;
            if (utils::case_insensitive_equal(request.method, "POST") ||
                utils::case_insensitive_equal(request.method, "PUT") ||
                utils::case_insensitive_equal(request.method, "PATCH") ||
                utils::case_insensitive_equal(request.method, "DELETE")) {
                curl_easy_setopt(m_curl, CURLOPT_POSTFIELDS, request.content.c_str());
                curl_easy_setopt(m_curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(request.content.size()));
            }
        }

        /// \brief Gets the full path to the CA certificate file.
        const char* get_ca_file_path() const {
#           if defined(_WIN32)
            m_ca_file = utils::get_exec_dir() + "\\curl-ca-bundle.crt";
            m_ca_file = utils::utf8_to_ansi(m_ca_file);
            if (m_ca_file.empty()) throw std::runtime_error("Cannot encode the default CA bundle path");
#           else
            m_ca_file = utils::get_exec_dir() + "/curl-ca-bundle.crt";
#           endif
            return m_ca_file.c_str();
        }
    }; // HttpRequestHandler

} // namespace kurlyk

#endif // KURLYK_HEADER_KURLYK_HTTP_HTTP_REQUEST_MANAGER_HTTP_REQUEST_HANDLER_HPP_INCLUDED
