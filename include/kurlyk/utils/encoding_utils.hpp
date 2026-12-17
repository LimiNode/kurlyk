#pragma once
#ifndef KURLYK_HEADER_KURLYK_UTILS_ENCODING_UTILS_HPP_INCLUDED
#define KURLYK_HEADER_KURLYK_UTILS_ENCODING_UTILS_HPP_INCLUDED

/// \file encoding_utils.hpp
/// \brief Provides character encoding conversion utilities (e.g., UTF-8 to ANSI).

namespace kurlyk {
namespace utils {

#   if defined(_WIN32)
    /// \brief Converts a UTF-8 string to an ANSI string (Windows-specific).
    /// \param utf8 The UTF-8 encoded string.
    /// \return The converted ANSI string, or an empty string on conversion or allocation failure.
    inline std::string utf8_to_ansi(const std::string& utf8) noexcept {
        try {
            const int wide_size = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
            if (!wide_size) return {};
            std::wstring wide(wide_size, L'\0');
            if (!MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, &wide[0], wide_size)) return {};

            const int size = WideCharToMultiByte(CP_ACP, 0, wide.c_str(), -1, nullptr, 0, nullptr, nullptr);
            if (!size) return {};
            std::string ansi(size, '\0');
            if (!WideCharToMultiByte(CP_ACP, 0, wide.c_str(), -1, &ansi[0], size, nullptr, nullptr)) return {};
            ansi.resize(size - 1); // Win32 includes the terminating null in both counts.
            return ansi;
        } catch (...) {
            return {};
        }
    }
#   endif

} // namespace utils
} // namespace kurlyk

#endif // KURLYK_HEADER_KURLYK_UTILS_ENCODING_UTILS_HPP_INCLUDED
