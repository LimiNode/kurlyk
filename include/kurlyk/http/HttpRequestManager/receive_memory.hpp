#pragma once
#ifndef KURLYK_HEADER_KURLYK_HTTP_HTTP_REQUEST_MANAGER_RECEIVE_MEMORY_HPP_INCLUDED
#define KURLYK_HEADER_KURLYK_HTTP_HTTP_REQUEST_MANAGER_RECEIVE_MEMORY_HPP_INCLUDED

/// \file receive_memory.hpp
/// \brief Accounts native HTTP receive blocks and the overlapping public response.

#include <atomic>
#include <cstring>
#include <limits>
#include <memory>
#include <tuple>

namespace kurlyk {
namespace detail {

    /// \brief Shared receive policy and charges for one HTTP engine.
    class HttpReceiveBudget {
    public:
        /// \brief Changes policy only between attempts, including unmetered attempts.
        bool set_limit(std::size_t bytes) noexcept {
            std::size_t idle = 0;
            if (!m_active.compare_exchange_strong(idle, configuring())) return false;
            m_limit.store(bytes);
            m_peak.store(0);
            m_active.store(0);
            return true;
        }

        /// \brief Returns the configured aggregate limit, or zero when disabled.
        std::size_t limit() const noexcept { return m_limit.load(); }

        /// \brief Returns outstanding staging and delivery charges.
        std::size_t used() const noexcept { return m_used.load(); }

        /// \brief Returns the largest simultaneous charge since configuration.
        std::size_t peak() const noexcept { return m_peak.load(); }

        /// \brief Pins the policy for one attempt, including the direct unmetered path.
        void begin() noexcept {
            std::size_t active = m_active.load();
            for (;;) {
                // A policy writer only stores two counters before reopening admission.
                if (active == configuring()) {
                    active = m_active.load();
                } else if (m_active.compare_exchange_weak(active, active + 1)) {
                    return;
                }
            }
        }

        /// \brief Acquires a charge before any corresponding allocation.
        bool acquire(std::size_t bytes) noexcept {
            const std::size_t configured = limit();
            const std::size_t cap = configured ? configured : (std::numeric_limits<std::size_t>::max)();
            std::size_t current = m_used.load();
            do {
                if (bytes > cap - current) return false;
            } while (!m_used.compare_exchange_weak(current, current + bytes));

            const std::size_t next = current + bytes;
            std::size_t previous = m_peak.load();
            while (previous < next && !m_peak.compare_exchange_weak(previous, next)) {}
            return true;
        }

        /// \brief Ends an attempt after all receive blocks have been freed.
        void end(std::size_t bytes) noexcept {
            if (bytes) m_used.fetch_sub(bytes);
            m_active.fetch_sub(1);
        }

    private:
        /// \brief Reserved active-count value while publishing a policy change.
        static std::size_t configuring() noexcept {
            return (std::numeric_limits<std::size_t>::max)();
        }

        std::atomic<std::size_t> m_active{0};
        std::atomic<std::size_t> m_limit{0};
        std::atomic<std::size_t> m_used{0};
        std::atomic<std::size_t> m_peak{0};
    };

    /// \brief Shares the process lifetime of the singleton HTTP manager across translation units.
    inline HttpReceiveBudget& receive_memory_budget() {
        static HttpReceiveBudget* const instance = new HttpReceiveBudget();
        return *instance;
    }

    /// \brief Owns exact-size body and header blocks for a single receive attempt.
    class HttpReceiveStorage {
    public:
        /// \brief Selects the direct or metered path for the full lifetime of the attempt.
        explicit HttpReceiveStorage(std::size_t request_limit)
            : m_budget(&receive_memory_budget()),
              m_limit(request_limit ? request_limit : (std::numeric_limits<std::size_t>::max)()) {
            m_budget->begin();
            m_enabled = request_limit || m_budget->limit();
        }

        HttpReceiveStorage(const HttpReceiveStorage&) = delete;
        HttpReceiveStorage& operator=(const HttpReceiveStorage&) = delete;

        /// \brief Returns all outstanding charges if setup or transfer was interrupted.
        ~HttpReceiveStorage() { release(); }

        /// \brief Returns true if either receive memory limit is enabled.
        bool enabled() const noexcept { return m_enabled; }

        /// \brief Returns the number of decoded body bytes already accepted.
        std::size_t body_size() const noexcept { return m_body_size; }

        /// \brief Copies one accepted write callback or rejects it as a whole.
        bool append_body(const char* data, std::size_t size) {
            if (!size) return true;
            if (!reserve_block(size, false)) return false;
            Block* block = new Block(size);
            std::memcpy(block->m_bytes.get(), data, size);
            *m_next_body = block;
            m_next_body = &block->m_next;
            m_body_size += size;
            return true;
        }

        /// \brief Copies a parsed key and value into one block, preserving duplicate keys.
        bool append_header(const char* line, const utils::detail::HttpHeaderFields& fields) {
            if (!fields.key_size) return true;
            if (fields.value_size > (std::numeric_limits<std::size_t>::max)() - fields.key_size) return false;
            const std::size_t size = fields.key_size + fields.value_size;
            if (!reserve_block(size, true)) return false;
            Block* block = new Block(size);
            block->m_key_size = fields.key_size;
            std::memcpy(block->m_bytes.get(), line, fields.key_size);
            if (fields.value_size) {
                std::memcpy(block->m_bytes.get() + fields.key_size, fields.value, fields.value_size);
            }
            *m_next_header = block;
            m_next_header = &block->m_next;
            ++m_header_count;
            return true;
        }

        /// \brief Builds one public output, checking capacity before transferring the payload.
        bool deliver(HttpResponse& response, const char* chunk = nullptr, std::size_t size = 0) const {
            if (!m_charge) return true;
            std::size_t remaining = m_delivery;
            if (!consume(remaining, sizeof(HttpResponse))) return false;

            // Build each public container once. The existing public types have no
            // allocator hook, so prepayment is supplemented by a capacity check.
            std::string body;
            if (chunk) {
                body.assign(chunk, size);
            } else if (m_body_size) {
                body.resize(m_body_size);
                std::size_t offset = 0;
                for (Block* block = m_body; block; block = block->m_next) {
                    std::memcpy(&body[offset], block->m_bytes.get(), block->m_size);
                    offset += block->m_size;
                }
            }
            if (!consume_string(remaining, body)) return false;

            Headers headers;
            if (m_header_count) headers.reserve(m_header_count);
            for (Block* block = m_headers; block; block = block->m_next) {
                const auto entry = headers.emplace(std::piecewise_construct,
                    std::forward_as_tuple(block->m_bytes.get(), block->m_key_size),
                    std::forward_as_tuple(block->m_bytes.get() + block->m_key_size,
                                          block->m_size - block->m_key_size));
                if (!consume(remaining, sizeof(Headers::value_type) + 3 * sizeof(void*)) ||
                    !consume_string(remaining, entry->first) ||
                    !consume_string(remaining, entry->second)) return false;
            }
            const std::size_t bucket_cost = 2 * sizeof(void*);
            if (headers.bucket_count() > remaining / bucket_cost) return false;

            response.content.swap(body);
            response.headers.swap(headers);
            return true;
        }

        /// \brief Frees storage before releasing charges, without recursive list destruction.
        void release() noexcept {
            if (!m_budget) return;
            free_blocks(m_body);
            free_blocks(m_headers);
            m_budget->end(m_charge);
            m_budget = nullptr;
            m_enabled = false;
            m_charge = m_delivery = m_body_size = m_header_count = 0;
        }

    private:
        /// \brief One retained fragment. A zero key length denotes a body block.
        struct Block {
            explicit Block(std::size_t size) : m_bytes(new char[size]), m_size(size) {}

            std::unique_ptr<char[]> m_bytes;
            std::size_t m_size;
            std::size_t m_key_size = 0;
            Block* m_next = nullptr;
        };

        /// \brief Charges the exact block and an allowance for one overlapping output.
        bool reserve_block(std::size_t size, bool header) noexcept {
            if (!m_enabled) return false;
            // Reserve room for string rounding and terminators, the initial
            // bucket array and per-header records, links and additional buckets.
            const std::size_t string_slack = 64;
            const std::size_t base = sizeof(HttpResponse) + string_slack + 32 * sizeof(void*);
            const std::size_t entry = sizeof(Headers::value_type) + 2 * string_slack + 8 * sizeof(void*);
            const std::size_t overhead = (m_charge ? 0 : base) + (header ? entry : 0);
            const std::size_t fixed = sizeof(Block) + overhead;
            const std::size_t available = m_limit - m_charge;
            if (available < fixed || size > (available - fixed) / 2) return false;
            const std::size_t bytes = fixed + 2 * size;
            if (!m_budget->acquire(bytes)) return false;

            // Allocation failures abort the attempt. Its destructor or terminal
            // delivery releases this reservation along with all earlier blocks.
            m_charge += bytes;
            m_delivery += overhead + size;
            return true;
        }

        /// \brief Checks a delivery charge without wrapping on a capacity near SIZE_MAX.
        static bool consume(std::size_t& remaining, std::size_t bytes) noexcept {
            if (bytes > remaining) return false;
            remaining -= bytes;
            return true;
        }

        /// \brief Includes capacity and the trailing null character, even for short strings.
        static bool consume_string(std::size_t& remaining, const std::string& value) noexcept {
            return consume(remaining, value.capacity()) && consume(remaining, 1);
        }

        /// \brief Iteratively destroys a possibly long chain of tiny fragments.
        static void free_blocks(Block*& head) noexcept {
            while (head) {
                Block* next = head->m_next;
                delete head;
                head = next;
            }
        }

        HttpReceiveBudget* m_budget;
        const std::size_t m_limit;
        bool m_enabled = false;
        std::size_t m_charge = 0;
        std::size_t m_delivery = 0;
        std::size_t m_body_size = 0;
        std::size_t m_header_count = 0;
        Block* m_body = nullptr;
        Block* m_headers = nullptr;
        Block** m_next_body = &m_body;
        Block** m_next_header = &m_headers;
    };

} // namespace detail
} // namespace kurlyk

#endif // KURLYK_HEADER_KURLYK_HTTP_HTTP_REQUEST_MANAGER_RECEIVE_MEMORY_HPP_INCLUDED
