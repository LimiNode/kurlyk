#pragma once
#ifndef KURLYK_HEADER_TESTS_INTEGRATION_PENDING_LOOPBACK_HPP_INCLUDED
#define KURLYK_HEADER_TESTS_INTEGRATION_PENDING_LOOPBACK_HPP_INCLUDED

#ifdef ASIO_STANDALONE
#include <asio.hpp>
#else
#include <boost/asio.hpp>
#endif
#include <string>

namespace test {

#ifdef ASIO_STANDALONE
namespace network = asio;
#else
namespace network = boost::asio;
#endif

/// \brief Keeps loopback TCP connections pending until cancellation or shutdown.
class PendingLoopback {
public:
    PendingLoopback()
        : m_listener(m_context, {network::ip::address_v4::loopback(), 0}) {}

    std::string url() const {
        return "http://127.0.0.1:" + std::to_string(m_listener.local_endpoint().port());
    }

private:
    network::io_context m_context;
    network::ip::tcp::acceptor m_listener;
};

} // namespace test

#endif
