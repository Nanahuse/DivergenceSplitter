#include "divergencesplitter/text.hpp"

#include <cstdint>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace divergencesplitter {

std::string path_to_utf8(const std::filesystem::path& path) {
    const auto value = path.u8string();
    return {reinterpret_cast<const char*>(value.data()), value.size()};
}

std::filesystem::path path_from_utf8(std::string_view value) {
    std::u8string text;
    text.assign(reinterpret_cast<const char8_t*>(value.data()), value.size());
    return std::filesystem::path{text};
}

std::string to_utf8(std::wstring_view value) {
    if (value.empty()) {
        return {};
    }
#ifdef _WIN32
    const int size = WideCharToMultiByte(
        CP_UTF8,
        0,
        value.data(),
        static_cast<int>(value.size()),
        nullptr,
        0,
        nullptr,
        nullptr
    );
    if (size <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(
        CP_UTF8,
        0,
        value.data(),
        static_cast<int>(value.size()),
        result.data(),
        size,
        nullptr,
        nullptr
    );
    return result;
#else
    return std::string{value.begin(), value.end()};
#endif
}

std::wstring to_wide(std::string_view value) {
    if (value.empty()) {
        return {};
    }
#ifdef _WIN32
    const int size = MultiByteToWideChar(
        CP_UTF8,
        0,
        value.data(),
        static_cast<int>(value.size()),
        nullptr,
        0
    );
    if (size <= 0) {
        return {};
    }
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(
        CP_UTF8,
        0,
        value.data(),
        static_cast<int>(value.size()),
        result.data(),
        size
    );
    return result;
#else
    return std::wstring{value.begin(), value.end()};
#endif
}

std::wstring to_wide_strict(std::string_view value, std::wstring_view on_error) {
    if (value.empty()) {
        return {};
    }
#ifdef _WIN32
    const int size = MultiByteToWideChar(
        CP_UTF8,
        MB_ERR_INVALID_CHARS,
        value.data(),
        static_cast<int>(value.size()),
        nullptr,
        0
    );
    if (size <= 0) {
        return std::wstring{on_error};
    }
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8,
            MB_ERR_INVALID_CHARS,
            value.data(),
            static_cast<int>(value.size()),
            result.data(),
            size
        ) != size) {
        return std::wstring{on_error};
    }
    return result;
#else
    std::wstring result;
    result.reserve(value.size());
    std::size_t index = 0;
    while (index < value.size()) {
        const auto lead = static_cast<unsigned char>(value[index]);
        std::uint32_t code_point = 0;
        std::size_t length = 0;
        if (lead < 0x80) {
            code_point = lead;
            length = 1;
        } else if ((lead & 0xE0) == 0xC0) {
            code_point = lead & 0x1F;
            length = 2;
        } else if ((lead & 0xF0) == 0xE0) {
            code_point = lead & 0x0F;
            length = 3;
        } else if ((lead & 0xF8) == 0xF0) {
            code_point = lead & 0x07;
            length = 4;
        } else {
            return std::wstring{on_error};
        }
        if (index + length > value.size()) {
            return std::wstring{on_error};
        }
        for (std::size_t offset = 1; offset < length; ++offset) {
            const auto continuation =
                static_cast<unsigned char>(value[index + offset]);
            if ((continuation & 0xC0) != 0x80) {
                return std::wstring{on_error};
            }
            code_point = (code_point << 6U) | (continuation & 0x3FU);
        }
        if ((length == 2 && code_point < 0x80U)
            || (length == 3 && code_point < 0x800U)
            || (length == 4 && code_point < 0x10000U)
            || (code_point >= 0xD800U && code_point <= 0xDFFFU)
            || code_point > 0x10FFFFU) {
            return std::wstring{on_error};
        }
        result.push_back(static_cast<wchar_t>(code_point));
        index += length;
    }
    return result;
#endif
}

}  // namespace divergencesplitter
