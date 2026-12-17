#pragma once
#ifndef KURLYK_HEADER_KURLYK_STARTUP_RUNTIME_HPP_INCLUDED
#define KURLYK_HEADER_KURLYK_STARTUP_RUNTIME_HPP_INCLUDED

/// \file runtime.hpp
/// \brief Provides manual initialization and shutdown functions for the Kurlyk network system.

namespace kurlyk {

    /// \brief Initializes the Kurlyk library, setting up necessary managers and the network worker.
    /// \param use_async If true, enables asynchronous processing for requests.
    /// Call this function before using the library to ensure all components are initialized.
    inline void init(const bool use_async = true) {
        auto &instance = core::NetworkWorker::get_instance();
#       if KURLYK_HTTP_SUPPORT
        instance.register_manager(&HttpRequestManager::get_instance());
#       endif
#       if KURLYK_WEBSOCKET_SUPPORT
        instance.register_manager(&WebSocketManager::get_instance());
#       endif
        instance.start(use_async);
    }

    /// \brief Deinitializes the Kurlyk library, stopping async processing or cleaning up synchronous state.
    /// Call this function after manual init(true) or init(false) before exiting the application.
    inline void deinit() {
        core::NetworkWorker::get_instance().stop();
    }

    /// \brief Processes pending requests (used in synchronous mode).
    /// This function should be called periodically if the library is used in synchronous mode.
    inline void process() {
        core::NetworkWorker::get_instance().process();
    }

    /// \brief Requests the same one-shot shutdown as deinit().
    /// \note From a callback the processor drains after returning. External callers wait for completion.
    inline void shutdown() {
        core::NetworkWorker::get_instance().shutdown();
    }

    /// \brief Registers a global error handler for the network worker.
    /// \param handler Callback invoked when an error is reported.
    inline void add_error_handler(::kurlyk::core::NetworkWorker::ErrorHandler handler) {
        ::kurlyk::core::NetworkWorker::get_instance().add_error_handler(std::move(handler));
    }

} // namespace kurlyk

#endif // KURLYK_HEADER_KURLYK_STARTUP_RUNTIME_HPP_INCLUDED
