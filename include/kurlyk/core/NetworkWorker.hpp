#pragma once
#ifndef KURLYK_HEADER_KURLYK_CORE_NETWORK_WORKER_HPP_INCLUDED
#define KURLYK_HEADER_KURLYK_CORE_NETWORK_WORKER_HPP_INCLUDED

/// \file NetworkWorker.hpp
/// \brief Manages and processes network tasks such as HTTP requests and WebSocket events in a separate thread.

#define KURLYK_HANDLE_ERROR(e, msg) \
    ::kurlyk::core::NetworkWorker::get_instance().handle_error((e), (msg), __FILE__, __LINE__, __FUNCTION__)

#include <thread>

namespace kurlyk {
namespace core {

    /// \class NetworkWorker
    /// \brief Singleton worker that manages asynchronous network operations, including HTTP requests and WebSocket events.
    ///
    /// The `NetworkWorker` is responsible for managing and processing network-related tasks in a separate thread.
    /// It supports adding tasks to a queue, notifying and starting the worker thread, and handling graceful shutdown.
    class NetworkWorker {
    public:
        using ErrorHandler = std::function<void(const std::exception&, const char*, const char*, int, const char*)>;

        /// \brief Get the singleton instance of NetworkWorker.
        /// \return Reference to the singleton instance.
        static NetworkWorker& get_instance() {
            static NetworkWorker* instance = new NetworkWorker();
            return *instance;
        }

        /// \brief Registers a callback for handling network errors.
        /// \param handler Function invoked when an error is dispatched.
        void add_error_handler(ErrorHandler handler) {
            std::lock_guard<std::mutex> lock(m_error_handlers_mutex);
            m_error_handlers.push_back(std::move(handler));
        }

        /// \brief Dispatches an exception to all registered error handlers.
        /// \param e   The thrown exception.
        /// \param msg Additional context message.
        /// \param file Source file where the error occurred.
        /// \param line Line number where the error occurred.
        /// \param func Function name where the error occurred.
        void handle_error(
                const std::exception& e,
                const char* msg,
                const char* file,
                int line,
                const char* func) {

            std::unique_lock<std::mutex> lock(m_error_handlers_mutex);
            if (m_error_handlers.empty()) return;
            std::vector<ErrorHandler> handlers = m_error_handlers;
            lock.unlock();

            for (const auto& handler : handlers) {
                try {
                    handler(e, msg, file, line, func);
                } catch (...) {
                    // Never let handler crash the system
                }
            }
        }

        /// \brief Handles an exception captured as exception_ptr.
        /// \param eptr The captured exception.
        /// \param msg Custom message for context.
        /// \param file File where the error occurred.
        /// \param line Line number where the error occurred.
        /// \param func Function name where the error occurred.
        void handle_error(
                std::exception_ptr eptr,
                const char* msg,
                const char* file,
                int line,
                const char* func) {

            if (!eptr) return;

            try {
                std::rethrow_exception(eptr);
            } catch (const std::exception& e) {
                handle_error(e, msg, file, line, func);
            } catch (...) {
                const std::runtime_error unknown("Unknown non-std::exception");
                handle_error(unknown, msg, file, line, func);
            }
        }

        /// \brief True only on the active background worker or manual processor.
        bool is_worker_thread() const {
            std::lock_guard<std::mutex> lock(m_lifecycle_mutex);
            return m_processor == std::this_thread::get_id();
        }

        /// \brief True from the start of the one-shot shutdown, including after the drain.
        bool is_stopping() const {
            return m_shutdown.load();
        }

        /// \brief Enqueues a task unless the last shutdown drain has closed the queue.
        /// \return False on rejection, leaving the task with the caller.
        bool try_add_task(std::function<void()>&& task) {
            {
                std::lock_guard<std::mutex> lock(m_tasks_list_mutex);
                if (m_tasks_closed) return false;
                m_tasks_list.push_back(std::move(task));
            }
            notify();
            return true;
        }

        /// \brief Schedules a worker task while the dispatch queue is open.
        void add_task(std::function<void()> task) {
            try_add_task(std::move(task));
        }

        /// \brief Registers a manager that remains valid for the lifetime of the worker.
        void register_manager(INetworkTaskManager* manager) {
            std::lock_guard<std::mutex> lock(m_managers_mutex);
            if (std::find(m_managers.begin(), m_managers.end(), manager) == m_managers.end()) {
                m_managers.push_back(manager);
            }
        }

        /// \brief Advances manual processing once. Nested and concurrent pumps are ignored.
        void process() {
            {
                std::lock_guard<std::mutex> lock(m_lifecycle_mutex);
                if (!m_started || m_future.valid() || m_shutdown || m_processor != std::thread::id()) return;
                m_processor = std::this_thread::get_id();
            }
            process_once();
            {
                std::lock_guard<std::mutex> lock(m_lifecycle_mutex);
                if (!m_shutdown) {
                    m_processor = std::thread::id();
                    return;
                }
            }
            drain();
        }

        /// \brief Waits for cancellation, advancing a manual worker when no pump is active.
        /// \pre The caller is outside the processor.
        void wait_for_cancellation(std::future<void>& completion) {
            {
                std::unique_lock<std::mutex> lock(m_lifecycle_mutex);
                if (m_future.valid()) {
                    lock.unlock();
                    completion.wait();
                    return;
                }
            }
            do {
                process();
            } while (completion.wait_for(std::chrono::milliseconds(1)) != std::future_status::ready);
        }

        /// \brief Wakes up the background worker.
        void notify() {
            std::lock_guard<std::mutex> lock(m_notify_mutex);
            m_notify = true;
            m_notify_condition.notify_one();
        }

        /// \brief Starts background or manual processing once.
        void start(bool use_async) {
            std::lock_guard<std::mutex> lock(m_lifecycle_mutex);
            if (m_started) return;
            if (use_async) {
                m_future = std::async(std::launch::async, [this]() { run(); }).share();
            }
            m_started = true;
        }

        /// \brief Requests shutdown. External callers wait for a single serialized drain.
        /// \note The processor itself can only request shutdown until its callback returns.
        void stop() {
            std::unique_lock<std::mutex> lock(m_lifecycle_mutex);
            if (!m_started) return;
            m_shutdown = true;
            if (m_processor == std::this_thread::get_id()) return;
            if (m_future.valid()) {
                auto done = m_future;
                lock.unlock();
                notify();
                done.wait();
                return;
            }
            if (m_finished) return;
            if (m_processor != std::thread::id()) {
                m_stopped_condition.wait(lock, [this]() { return m_finished; });
                return;
            }
            m_processor = std::this_thread::get_id();
            lock.unlock();
            drain();
        }

        /// \brief Stops the worker and its managers on the processing thread.
        void shutdown() {
            stop();
        }

    private:
        mutable std::mutex          m_lifecycle_mutex;                ///< Protects startup and exclusive processing ownership.
        std::condition_variable     m_stopped_condition;              ///< External stop callers waiting on a manual pump.
        bool                        m_started = false;
        bool                        m_finished = false;
        std::shared_future<void>    m_future;
        std::atomic<bool>           m_shutdown = ATOMIC_VAR_INIT(false);
        std::thread::id             m_processor;                       ///< Background thread or temporary manual owner.
        std::mutex                  m_notify_mutex;
        std::condition_variable     m_notify_condition;
        bool                        m_notify = false;
        mutable std::mutex          m_tasks_list_mutex;
        bool                        m_tasks_closed = false;           ///< Set atomically with observing the last empty queue.
        std::list<std::function<void()>> m_tasks_list;                  ///< List of tasks queued for processing by the worker.
        mutable std::mutex          m_managers_mutex;                   ///< Mutex protecting access to registered managers.
        std::vector<INetworkTaskManager*> m_managers;                   ///< List of registered network task managers.
        std::mutex                  m_error_handlers_mutex;             ///< Mutex guarding the error handler list.
        std::vector<ErrorHandler>   m_error_handlers;                   ///< Collection of registered error handlers.


        /// \brief Private constructor to enforce singleton pattern.
        NetworkWorker() {
            utils::convert_user_agent_to_sec_ch_ua("");
            utils::is_valid_email_id("");
        }

        /// \brief Private destructor, ensuring the worker thread stops on destruction.
        ~NetworkWorker() {
            stop();
        }

        /// \brief Deleted copy constructor to enforce the singleton pattern.
        NetworkWorker(const NetworkWorker&) = delete;

        /// \brief Deleted copy assignment operator to enforce the singleton pattern.
        NetworkWorker& operator=(const NetworkWorker&) = delete;

        // Snapshot non-owning manager pointers under the registry lock. A callback
        // can register a manager or call init() without blocking the current pump.
        std::vector<INetworkTaskManager*> managers() const {
            std::lock_guard<std::mutex> lock(m_managers_mutex);
            return m_managers;
        }

        void run() {
            {
                std::lock_guard<std::mutex> lock(m_lifecycle_mutex);
                m_processor = std::this_thread::get_id();
            }
            while (!m_shutdown) {
                const bool busy = is_loaded();
                std::unique_lock<std::mutex> lock(m_notify_mutex);
                const auto ready = [this]() { return m_notify || m_shutdown; };
                if (busy) {
                    m_notify_condition.wait_for(lock, std::chrono::milliseconds(1), ready);
                } else {
                    m_notify_condition.wait(lock, ready);
                }
                m_notify = false;
                lock.unlock();
                if (!m_shutdown) process_once();
            }
            drain();
        }

        void process_once() {
            for (auto* manager : managers()) {
                if (m_shutdown) break;
                try {
                    manager->process();
                } catch (...) {
                    KURLYK_HANDLE_ERROR(std::current_exception(), "Exception while processing network requests");
                }
            }
            process_tasks(false);
        }

        void drain() {
            for (auto* manager : managers()) {
                try {
                    manager->shutdown();
                } catch (...) {
                    KURLYK_HANDLE_ERROR(std::current_exception(), "Exception during manager shutdown");
                }
            }
            process_tasks(true);
            {
                std::lock_guard<std::mutex> lock(m_lifecycle_mutex);
                m_finished = true;
                m_processor = std::thread::id();
            }
            m_stopped_condition.notify_all();
        }

        // During shutdown a callback can still schedule a notification. Closing
        // and testing the queue under one lock prevents a lost last producer.
        void process_tasks(bool closing) {
            do {
                std::list<std::function<void()>> tasks;
                {
                    std::lock_guard<std::mutex> lock(m_tasks_list_mutex);
                    if (!closing && m_shutdown) return;
                    if (m_tasks_list.empty()) {
                        if (closing) m_tasks_closed = true;
                        return;
                    }
                    tasks.swap(m_tasks_list);
                }
                for (auto& task : tasks) {
                    try {
                        if (task) task();
                    } catch (...) {
                        KURLYK_HANDLE_ERROR(std::current_exception(), "Exception in network worker task");
                    }
                }
            } while (closing);
        }

        bool is_loaded() const {
            for (auto* manager : managers()) {
                if (manager->is_loaded()) return true;
            }
            std::lock_guard<std::mutex> lock(m_tasks_list_mutex);
            return !m_tasks_list.empty();
        }

    }; // NetworkWorker

} // namespace core
} // namespace kurlyk

#endif // KURLYK_HEADER_KURLYK_CORE_NETWORK_WORKER_HPP_INCLUDED
