#pragma once
#ifndef KURLYK_HEADER_KURLYK_HTTP_HTTP_REQUEST_MANAGER_HPP_INCLUDED
#define KURLYK_HEADER_KURLYK_HTTP_HTTP_REQUEST_MANAGER_HPP_INCLUDED

/// \file HttpRequestManager.hpp
/// \brief Manages and processes HTTP requests using a singleton pattern.

#include <limits>
#include <type_traits>
#include <unordered_map>

#include "HttpRequestManager/HttpRequestContext.hpp"
#include "HttpRequestManager/HttpRequestHandler.hpp"
#include "HttpRequestManager/HttpRateLimitDelay.hpp"
#include "HttpRequestManager/HttpRateLimitHandle.hpp"
#include "HttpRequestManager/HttpRateLimiter.hpp"
#include "HttpRequestManager/HttpBatchRequestHandler.hpp"


namespace kurlyk {

    namespace detail {
        inline SubmitResult submit_http_future_request(
            std::unique_ptr<HttpRequest> request,
            const std::shared_ptr<std::promise<HttpResponsePtr>>& promise);

        /// \brief Tracks network admission and result delivery for one HTTP group.
        struct HttpGroupCounts {
            std::size_t outstanding = 0; ///< Includes callbacks that have not returned.
            std::size_t admitted = 0;    ///< Includes pending, active and retrying requests.
        };
        using HttpGroupMap = std::unordered_map<uint64_t, HttpGroupCounts>;

        /// \brief Commits the queue entry and both counters under the manager lock.
        /// \note On failure the caller retains the context so user captures outlive the lock.
        template<class PendingQueue>
        void enqueue_http_request(
                PendingQueue& pending,
                HttpGroupMap& groups,
                uint64_t group_id,
                std::unique_ptr<HttpRequestContext>& context) {
            auto* counts = group_id ? &groups[group_id] : nullptr;
            try {
                pending.push_back(std::move(context));
            } catch (...) {
                // Only a new entry has no outstanding work. A final callback may
                // still own the group after releasing its last admission slot.
                if (counts && !counts->outstanding) groups.erase(group_id);
                throw;
            }
            if (counts) {
                ++counts->outstanding;
                ++counts->admitted;
            }
        }
    }

    /// \class HttpRequestManager
    /// \brief Manages and processes HTTP requests using a singleton pattern.
    /// \note All process_*(), is_loaded(), and shutdown() must be called exclusively from the NetworkWorker thread. m_mutex guards public entry points and group waiters.
    class HttpRequestManager final : public core::INetworkTaskManager {
    public:

        /// \brief Get the singleton instance of HttpRequestManager.
        /// \return Reference to the singleton instance.
        static HttpRequestManager& get_instance() {
            static HttpRequestManager* instance = new HttpRequestManager();
            return *instance;
        }

        /// \brief Adds a new HTTP request to the manager.
        /// \param request_ptr Unique pointer to the HTTP request object containing request details.
        /// \param callback Callback function invoked when the request completes.
        /// \return True if the request was successfully added, false if admission was rejected.
        bool add_request(
                std::unique_ptr<HttpRequest> request_ptr,
                HttpResponseCallback callback) {
            return submit_request(std::move(request_ptr), std::move(callback)).accepted;
        }

        /// \brief Attempts to enqueue a new HTTP request and reports the admission result.
        /// \param request_ptr Unique pointer to the HTTP request object containing request details.
        /// \param callback Callback function invoked when the request completes.
        /// \return SubmitResult describing whether the request was accepted into the pending queue.
        SubmitResult submit_request(
                std::unique_ptr<HttpRequest> request_ptr,
                HttpResponseCallback callback) {
            return submit_request_impl(std::move(request_ptr), std::move(callback), nullptr);
        }

    private:
        friend class HttpClient;
        friend SubmitResult detail::submit_http_future_request(
            std::unique_ptr<HttpRequest>, const std::shared_ptr<std::promise<HttpResponsePtr>>&);

        SubmitResult submit_request_impl(
                std::unique_ptr<HttpRequest> request_ptr,
                HttpResponseCallback callback,
                std::shared_ptr<std::promise<HttpResponsePtr>> promise,
                uint64_t client_group_id = 0,
                std::size_t client_limit = 0) {
            // Destroy user captures after unlocking even if admission allocation fails.
            std::unique_ptr<HttpRequestContext> context;
            std::unique_lock<std::mutex> lock(m_mutex);
            if (m_shutdown || core::NetworkWorker::get_instance().is_stopping()) {
                return SubmitResult{false, utils::make_error_code(utils::ClientError::ShuttingDown)};
            }

            const std::size_t queue_limit = m_max_pending_requests.load();
            if ((queue_limit && m_pending_requests.size() >= queue_limit) ||
                (client_limit && group_admission_count_unlocked(client_group_id) >= client_limit)) {
                return SubmitResult{false, utils::make_error_code(utils::ClientError::QueueLimitExceeded)};
            }

            const uint64_t group_id = request_ptr ? request_ptr->group_id : 0;
            context.reset(new HttpRequestContext());
            context->request = std::move(request_ptr);
            context->callback = std::move(callback);
            context->in_flight_token = m_next_in_flight_token;
            if (promise) {
                context->m_settle_future = [this, group_id, promise](HttpResponsePtr response) {
                    complete_group_request(group_id, promise.get(), std::move(response));
                };
            } else if (group_id != 0) {
                context->on_group_complete = [this, group_id]() {
                    complete_group_request(group_id);
                };
            }
            if (group_id != 0) {
                context->on_admission_release = [this, group_id]() {
                    release_group_admission(group_id);
                };
            }
            detail::enqueue_http_request(m_pending_requests, m_group_counts, group_id, context);
            ++m_next_in_flight_token;
            lock.unlock();
            core::NetworkWorker::get_instance().notify();
            return SubmitResult{true, std::error_code()};
        }

    public:
        /// \brief Creates a rate-limit handle with specified parameters.
        /// \param requests_per_period Maximum number of requests allowed in the specified period.
        /// \param period_ms Time period in milliseconds during which the rate limit applies.
        /// \param sequential When true, no other request sharing this limit may start until
        ///        the current request (including all its retries) has finished.
        /// \return RAII handle for the created rate limit.
        HttpRateLimitHandlePtr create_rate_limit(long requests_per_period, long period_ms, bool sequential = false) {
            return m_rate_limiter.create_limit_handle(requests_per_period, period_ms, sequential);
        }

        /// \brief Returns a handle for a registered rate limit ID.
        /// \note Returns empty if the manager-owned handle was already released.
        HttpRateLimitHandlePtr get_rate_limit(long limit_id) {
            return m_rate_limiter.get_limit(limit_id);
        }

        /// \brief Removes an existing rate limit with the specified identifier.
        /// \param limit_id The unique identifier of the rate limit to be removed.
        /// \return True if the rate limit was successfully removed, or false if the rate limit ID was not found.
        bool remove_limit(long limit_id) {
            return m_rate_limiter.remove_limit(limit_id);
        }

        /// \brief Releases manager-owned handle for the specified rate-limit handle.
        /// \note Physical limit data may remain alive while requests still hold handles.
        bool remove_limit(const HttpRateLimitHandlePtr& limit) {
            return m_rate_limiter.remove_limit(limit);
        }

        /// \brief Checks if a request is allowed by two optional rate-limit handles.
        /// \param general_limit General rate-limit handle (may be empty).
        /// \param specific_limit Specific rate-limit handle (may be empty).
        /// \param in_flight_token Token identifying the in-flight request; 0 skips sequential checks.
        /// \param general_key Partition key for the general limit; empty means default shared state.
        /// \param specific_key Partition key for the specific limit; empty means default shared state.
        /// \return True if the request is allowed, false otherwise.
        bool allow_request(
                const HttpRateLimitHandlePtr& general_limit,
                const HttpRateLimitHandlePtr& specific_limit,
                uint64_t in_flight_token,
                const std::string& general_key,
                const std::string& specific_key) {
            return m_rate_limiter.allow_request(
                general_limit, specific_limit, in_flight_token, general_key, specific_key);
        }

        /// \brief Releases in-flight tokens for sequential rate limits.
        /// \param general_limit General rate-limit handle (may be empty).
        /// \param specific_limit Specific rate-limit handle (may be empty).
        /// \param in_flight_token Token identifying the in-flight request; 0 is a no-op.
        /// \param general_key Partition key for the general limit.
        /// \param specific_key Partition key for the specific limit.
        void release_request(
                const HttpRateLimitHandlePtr& general_limit,
                const HttpRateLimitHandlePtr& specific_limit,
                uint64_t in_flight_token,
                const std::string& general_key,
                const std::string& specific_key) {
            m_rate_limiter.release_request(
                general_limit, specific_limit, in_flight_token, general_key, specific_key);
        }

        /// \brief Calculates delay until request is allowed by two handles.
        /// \tparam Duration Duration type; defaults to `std::chrono::milliseconds`.
        /// \param general_limit General rate-limit handle (may be empty).
        /// \param specific_limit Specific rate-limit handle (may be empty).
        /// \param general_key Partition key for the general limit; empty means default shared state.
        /// \param specific_key Partition key for the specific limit; empty means default shared state.
        /// \return RateLimitDelay describing the maximum delay across both dimensions.
        template<typename Duration = std::chrono::milliseconds>
        RateLimitDelay<Duration> time_until_next_allowed(
            const HttpRateLimitHandlePtr& general_limit,
            const HttpRateLimitHandlePtr& specific_limit,
            const std::string& general_key,
            const std::string& specific_key
            ) {
            return m_rate_limiter.time_until_next_allowed<Duration>(
                general_limit, specific_limit, general_key, specific_key);
        }

        /// \brief Generates a new unique request ID.
        /// \return A new unique request ID.
        uint64_t generate_request_id() {
            return m_request_id_counter++;
        }

        /// \brief Generates a new group ID.
        /// \return A new group ID.
        uint64_t generate_group_id() {
            return m_group_id_counter++;
        }

        /// \brief Sets the maximum number of pending requests accepted into the global queue.
        /// \param max_pending_requests Queue limit, or `0` to keep the queue unbounded.
        void set_max_pending_requests(std::size_t max_pending_requests) {
            m_max_pending_requests.store(max_pending_requests);
        }

        /// \brief Returns the current maximum pending request count.
        /// \return Configured queue limit, or `0` if the queue is unbounded.
        std::size_t max_pending_requests() const {
            return m_max_pending_requests.load();
        }

        /// \brief Checks whether an admitted request remains outstanding for a group.
        /// \param group_id Group ID to inspect.
        /// \return True if at least one managed request belongs to this group.
        bool has_requests_by_group_id(uint64_t group_id) const {
            return group_request_count(group_id) != 0;
        }

        /// \brief Counts requests still awaiting final callback return or future publication.
        /// \param group_id Group ID to inspect.
        /// \return Number of managed requests that belong to this group.
        std::size_t group_request_count(uint64_t group_id) const {
            std::lock_guard<std::mutex> lock(m_mutex);
            return group_request_count_unlocked(group_id);
        }

        /// \brief Registers a callback for the next observed idle state of a group.
        /// \return A removable waiter ID, or zero if already idle. An idle notification
        /// is dispatched by the processor, synchronously only after its final drain.
        uint64_t wait_requests_by_group_id(uint64_t group_id, std::function<void()> callback) {
            const uint64_t id = register_group_waiter(group_id, callback);
            if (!id) dispatch_idle_notification(std::move(callback));
            return id;
        }

        /// \brief Removes a previously registered group waiter.
        /// \return True if the waiter was removed before notification.
        bool cancel_wait_requests_by_group_id(uint64_t group_id, uint64_t waiter_id) {
            if (group_id == 0 || waiter_id == 0) return false;

            // Destroy the callback's captures only after releasing the manager lock.
            std::function<void()> removed;
            std::lock_guard<std::mutex> lock(m_mutex);
            auto group_it = m_group_waiters.find(group_id);
            if (group_it == m_group_waiters.end()) return false;
            if (!group_it->second) return false;
            auto& waiters = *group_it->second;
            for (auto it = waiters.begin(); it != waiters.end(); ++it) {
                if (it->id != waiter_id) continue;
                removed = std::move(it->callback);
                waiters.erase(it);
                if (waiters.empty()) m_group_waiters.erase(group_it);
                return true;
            }
            return false;
        }

        /// \brief Registers a nonwaiting cancellation for one request.
        /// \return True if accepted, including a no-op for a missing ID. False during shutdown.
        bool try_cancel_request_by_id(uint64_t request_id, std::function<void()> callback = {}) {
            return enqueue_cancel(CancelScope::Request, request_id, callback, false);
        }

        /// \brief Registers a nonwaiting cancellation for a snapshot of a group.
        /// \return True if accepted. A rejected intent never invokes its callback.
        bool try_cancel_requests_by_group_id(uint64_t group_id, std::function<void()> callback = {}) {
            return enqueue_cancel(CancelScope::Group, group_id, callback, false);
        }

        /// \brief Cancels a request and acknowledges even after shutdown (then inline).
        void cancel_request_by_id(uint64_t request_id, std::function<void()> callback) {
            if (!enqueue_cancel(CancelScope::Request, request_id, callback, true)) {
                dispatch_idle_notification(std::move(callback));
            }
        }

        /// \brief Cancels a group and acknowledges even after shutdown (then inline).
        void cancel_requests_by_group_id(uint64_t group_id, std::function<void()> callback) {
            if (!enqueue_cancel(CancelScope::Group, group_id, callback, true)) {
                dispatch_idle_notification(std::move(callback));
            }
        }

        /// \brief Processes requests and cancellations on the exclusive processor.
        void process() override {
            if (m_shutdown) return;
            process_pending_requests();
            process_cancel_requests();
            if (core::NetworkWorker::get_instance().is_stopping()) return;
            process_active_requests();
            process_retry_failed_requests();
            // Includes intents registered by streaming or retry callbacks.
            process_cancel_requests();
        }

        /// \brief Completes every request, then closes and drains cancellation admission.
        void shutdown() override {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_shutdown) return;
                m_shutdown = true;
            }
            process_cancel_requests();
            cleanup_pending_requests();
            m_active_request_batches.clear();
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_drained = true;
            }
            // Legacy cancellations registered during terminal callbacks are
            // acknowledged after all requests in the snapshot have completed.
            process_cancel_requests();
        }

        /// \brief Checks if there are active, pending, or failed requests.
        /// \return True if there are requests still being managed, otherwise false.
        bool is_loaded() const override {
            std::lock_guard<std::mutex> lock(m_mutex);
            return
                !m_pending_requests.empty() ||
                !m_failed_requests.empty() ||
                !m_active_request_batches.empty() ||
                !m_group_counts.empty() ||
                static_cast<bool>(m_cancellations);
        }

    private:
        mutable std::mutex                                  m_mutex;                  ///< Mutex to protect access to manager state shared with public entry points.
        std::list<std::unique_ptr<HttpRequestContext>>      m_pending_requests;       ///< List of pending HTTP requests awaiting processing.
        std::list<std::unique_ptr<HttpRequestContext>>      m_failed_requests;        ///< List of failed HTTP requests for retrying.
        std::list<std::unique_ptr<HttpBatchRequestHandler>> m_active_request_batches; ///< List of currently active HTTP request batches.
        using callback_list_t = std::list<std::function<void()>>;
        struct CancelIntent {
            uint64_t before = 0;
            callback_list_t callbacks;
        };
        using cancel_map_t = std::unordered_map<uint64_t, CancelIntent>;
        enum class CancelScope { Request, Group };
        struct Cancellations {
            cancel_map_t requests;
            cancel_map_t groups;
        };

        struct GroupWaiter {
            uint64_t id;
            std::function<void()> callback;
        };
        using waiter_list_t = std::list<GroupWaiter>;
        using waiter_map_t = std::unordered_map<uint64_t, std::unique_ptr<waiter_list_t>>;
        // Detach queues by pointer. On some standard libraries even an empty
        // list or a moved-from hash table allocates a sentinel during shutdown.
        std::unique_ptr<Cancellations>                      m_cancellations;
        waiter_map_t                                       m_group_waiters;            ///< Map of group IDs to callbacks waiting until a group becomes idle.
        detail::HttpGroupMap                               m_group_counts;            ///< Admission and completion counts protected by m_mutex.
        HttpRateLimiter                                     m_rate_limiter;           ///< Rate limiter for controlling request frequency.
        uint64_t                                            m_next_in_flight_token = 1; ///< Serialized by m_mutex.
        std::atomic<uint64_t>                               m_request_id_counter = ATOMIC_VAR_INIT(1); ///< Atomic counter for unique request IDs.
        std::atomic<uint64_t>                               m_group_id_counter = ATOMIC_VAR_INIT(1); ///< Atomic counter for group IDs.
        uint64_t                                            m_waiter_id_counter = 1;    ///< Counter for group waiter IDs.
        bool                                                m_shutdown = false;         ///< Manager shutdown has begun.
        bool                                                m_drained = false;          ///< No remaining requests can be cancelled.
        std::atomic<std::size_t>                            m_max_pending_requests = ATOMIC_VAR_INIT(0); ///< Maximum number of requests accepted into the pending queue, or zero if unbounded.

        std::size_t group_request_count_unlocked(uint64_t group_id) const {
            if (group_id == 0) return 0;
            const auto it = m_group_counts.find(group_id);
            return it == m_group_counts.end() ? 0 : it->second.outstanding;
        }

        std::size_t group_admission_count_unlocked(uint64_t group_id) const {
            if (group_id == 0) return 0;
            const auto it = m_group_counts.find(group_id);
            return it == m_group_counts.end() ? 0 : it->second.admitted;
        }

        void release_group_admission(uint64_t group_id) {
            std::lock_guard<std::mutex> lock(m_mutex);
            const auto it = m_group_counts.find(group_id);
            if (it != m_group_counts.end() && it->second.admitted != 0) {
                --it->second.admitted;
            }
        }

        uint64_t register_group_waiter(uint64_t group_id, std::function<void()>& callback) {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (group_request_count_unlocked(group_id) == 0) return 0;
            const auto id = m_waiter_id_counter++;
            auto& waiters = m_group_waiters[group_id];
            if (!waiters) waiters.reset(new waiter_list_t());
            waiters->emplace_back();
            waiters->back().id = id;
            waiters->back().callback = std::move(callback);
            return id;
        }

        static void deliver_notification(const std::function<void()>& callback) noexcept {
            try {
                if (callback) callback();
            } catch (...) {
                try {
                    KURLYK_HANDLE_ERROR(std::current_exception(), "Exception in HTTP notification");
                } catch (...) {
                    // Error reporting must not prevent sibling notifications.
                }
            }
        }

        static void dispatch_idle_notification(std::function<void()> callback) {
            if (callback && !core::NetworkWorker::get_instance().try_add_task(std::move(callback))) {
                deliver_notification(callback);
            }
        }

        bool enqueue_cancel(CancelScope scope, uint64_t id,
                std::function<void()>& callback, bool legacy) {
            auto& worker = core::NetworkWorker::get_instance();
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_drained || (!legacy && (m_shutdown || worker.is_stopping()))) return false;
                // Cancellation and submission share the same lock. Later submissions
                // using this ID or group must survive this intent.
                if (!m_cancellations) m_cancellations.reset(new Cancellations());
                auto& intents = scope == CancelScope::Request ? m_cancellations->requests : m_cancellations->groups;
                auto& intent = intents[id];
                if (callback) intent.callbacks.push_back(std::move(callback));
                intent.before = m_next_in_flight_token;
            }
            worker.notify();
            return true;
        }

        void complete_group_request(
                uint64_t group_id,
                std::promise<HttpResponsePtr>* promise = nullptr,
                HttpResponsePtr response = nullptr) {
            std::unique_ptr<waiter_list_t> ready_waiters;
            std::exception_ptr publication_error;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                auto count_it = m_group_counts.find(group_id);
                if (count_it != m_group_counts.end()) {
                    if (--count_it->second.outstanding == 0) {
                        m_group_counts.erase(count_it);
                        auto waiter_it = m_group_waiters.find(group_id);
                        if (waiter_it != m_group_waiters.end()) {
                            ready_waiters = std::move(waiter_it->second);
                            m_group_waiters.erase(waiter_it);
                        }
                    }
                }

                // Account for this request and publish its result before an idle
                // observer or another submission can acquire the group lock.
                if (promise) {
                    try {
                        promise->set_value(std::move(response));
                    } catch (...) {
                        publication_error = std::current_exception();
                    }
                }
            }

            if (ready_waiters) {
                for (const auto& waiter : *ready_waiters) deliver_notification(waiter.callback);
            }
            if (publication_error) std::rethrow_exception(publication_error);
        }

        /// \brief Processes all pending requests, moving valid requests to active batches or marking them as failed.
        void process_pending_requests() {
            std::unique_lock<std::mutex> lock(m_mutex);
            if (m_pending_requests.empty()) return;

            std::vector<std::unique_ptr<HttpRequestContext>> pending_request;
            std::list<std::unique_ptr<HttpRequestContext>> failed_requests;
            for (auto it = m_pending_requests.begin(); it != m_pending_requests.end();) {
                auto current = it++;
                auto& context = *current;
                if (m_cancellations && matches_cancel(context,
                        m_cancellations->requests, m_cancellations->groups)) continue;
                if (!context->request) {
                    failed_requests.splice(failed_requests.end(), m_pending_requests, current);
                    continue;
                }

                try {
                    const auto* request = context->request.get();
                    const auto token = context->in_flight_token;
                    if (!context->on_complete && (request->general_rate_limit || request->specific_rate_limit)) {
                        // The context owns the request until after completion. Arm once,
                        // before either partition can commit a sequential token.
                        context->on_complete = [this, request, token]() {
                            m_rate_limiter.release_request(request->general_rate_limit,
                                request->specific_rate_limit, token, request->general_rate_limit_key,
                                request->specific_rate_limit_key);
                        };
                    }
                    if (!m_rate_limiter.allow_request(request->general_rate_limit,
                            request->specific_rate_limit, token, request->general_rate_limit_key,
                            request->specific_rate_limit_key)) continue;

                    pending_request.push_back(std::move(context));
                    m_pending_requests.erase(current);
                } catch (...) {
                    // A failed allocation must not discard other admitted requests.
                    failed_requests.splice(failed_requests.end(), m_pending_requests, current);
                }
            }
            lock.unlock();

            for (const auto& context : failed_requests) {
                if (context->request) {
                    context->finish_unstarted(499, std::make_error_code(std::errc::not_enough_memory));
                } else {
                    context->finish_unstarted(400, utils::make_error_code(CURLE_OK));
                }
            }

            if (pending_request.empty()) return;
            try {
                std::unique_ptr<HttpBatchRequestHandler> batch(new HttpBatchRequestHandler(pending_request));
                m_active_request_batches.push_back(std::move(batch));
            } catch (...) {
                // Already constructed handlers own their contexts and unwind via RAII.
                for (auto& context : pending_request) {
                    if (context) context->finish_unstarted(499,
                        utils::make_error_code(utils::ClientError::AbortedDuringDestruction));
                }
            }
        }

        /// \brief Processes active requests, moving failed ones to the failed requests list for retrying.
        void process_active_requests() {
            auto it = m_active_request_batches.begin();
            while (it != m_active_request_batches.end()) {
                auto& request = *it;
                const bool finished = request->process();
                // A failed attempt can wait for a retry while another transfer
                // in the same multi handle remains active indefinitely.
                request->transfer_failed_requests_to(m_failed_requests);
                if (finished) it = m_active_request_batches.erase(it);
                else ++it;
            }
        }

        /// \brief Attempts to retry failed requests if their retry delay has passed.
        void process_retry_failed_requests() {
            auto it = m_failed_requests.begin();
            while (it != m_failed_requests.end()) {
                auto& request_context = *it;
                if (!request_context || !request_context->request) {
                    it = m_failed_requests.erase(it);
                    continue;
                }

                const auto now = std::chrono::steady_clock::now();
                const auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(now - request_context->start_time);
                const auto& retry_delay_ms = request_context->request->retry_delay_ms;
                if (duration.count() >= retry_delay_ms) {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    auto ready = it++;
                    m_pending_requests.splice(m_pending_requests.end(), m_failed_requests, ready);
                    continue;
                }
                ++it;
            }
        }

        /// \brief Processes and cancels HTTP requests based on their request or group IDs.
        void process_cancel_requests() {
            std::unique_lock<std::mutex> lock(m_mutex);
            if (!m_cancellations) return;

            auto cancellations = std::move(m_cancellations);
            const auto& requests_to_cancel = cancellations->requests;
            const auto& groups_to_cancel = cancellations->groups;

            // Both pending and retry-waiting requests own a prepared response.
            // Reuse the processor-owned list to detach all matching nodes.
            const auto first_retry = m_failed_requests.begin();
            for (auto it = m_pending_requests.begin(); it != m_pending_requests.end();) {
                auto current = it++;
                if (matches_cancel(*current, requests_to_cancel, groups_to_cancel)) {
                    m_failed_requests.splice(first_retry, m_pending_requests, current);
                }
            }
            lock.unlock();

            auto failed_it = m_failed_requests.begin();
            while (failed_it != m_failed_requests.end()) {
                const auto& request_context = *failed_it;
                if (!matches_cancel(request_context, requests_to_cancel, groups_to_cancel)) {
                    ++failed_it;
                    continue;
                }
                request_context->finish_unstarted(499, utils::make_error_code(utils::ClientError::CancelledByUser));
                failed_it = m_failed_requests.erase(failed_it);
            }

            auto batch = m_active_request_batches.begin();
            while (batch != m_active_request_batches.end()) {
                (*batch)->cancel_matching([&requests_to_cancel, &groups_to_cancel](HttpRequestHandler& handler) {
                    const uint64_t token = handler.get_in_flight_token();
                    return matches_intent(requests_to_cancel, handler.get_request_id(), token) ||
                           matches_intent(groups_to_cancel, handler.get_group_id(), token);
                });
                if ((*batch)->empty()) batch = m_active_request_batches.erase(batch);
                else ++batch;
            }

            invoke_cancel_callbacks(requests_to_cancel);
            invoke_cancel_callbacks(groups_to_cancel);
        }

        static bool matches_cancel(
                const std::unique_ptr<HttpRequestContext>& ctx,
                const cancel_map_t& requests_to_cancel,
                const cancel_map_t& groups_to_cancel) {
            if (!ctx || !ctx->request) return false;
            return matches_intent(requests_to_cancel, ctx->request->request_id, ctx->in_flight_token) ||
                   matches_intent(groups_to_cancel, ctx->request->group_id, ctx->in_flight_token);
        }

        static bool matches_intent(const cancel_map_t& intents, uint64_t id, uint64_t token) {
            if (id == 0) return false;
            const auto it = intents.find(id);
            return it != intents.end() && token < it->second.before;
        }

        static void invoke_cancel_callbacks(const cancel_map_t& requests_to_cancel) {
            for (const auto& request : requests_to_cancel) {
                for (const auto& callback : request.second.callbacks) {
                    deliver_notification(callback);
                }
            }
        }

        /// \brief Cleans up pending requests, marking each as failed and invoking its callback.
        void cleanup_pending_requests() {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_failed_requests.splice(m_failed_requests.begin(), m_pending_requests);
            lock.unlock();

            for (const auto& context : m_failed_requests) {
                context->finish_unstarted(499, utils::make_error_code(CURLE_OK));
            }
            m_failed_requests.clear();
        }

        /// \brief Private constructor to initialize global resources (e.g., cURL).
        HttpRequestManager() {
            curl_global_init(CURL_GLOBAL_ALL);
        }

        /// \brief Private destructor to clean up global resources.
        virtual ~HttpRequestManager() {
            curl_global_cleanup();
        }

        /// \brief Deleted copy constructor to enforce the singleton pattern.
        HttpRequestManager(const HttpRequestManager&) = delete;

        /// \brief Deleted copy assignment operator to enforce the singleton pattern.
        HttpRequestManager& operator=(const HttpRequestManager&) = delete;

    }; // HttpRequestManager

}; // namespace kurlyk

#endif // KURLYK_HEADER_KURLYK_HTTP_HTTP_REQUEST_MANAGER_HPP_INCLUDED
