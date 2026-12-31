// Small text helpers shared by the compiler's translation units.
#pragma once

#include <charconv>

#include "stone/base.hpp"

namespace stone {

// Appends to a Text; a failed growth is remembered so call sites stay short.
struct TextOut {
    Text& text;
    bool failed = false;
    void put(std::string_view bytes) {
        if (!failed && !text.append(bytes.data(), bytes.size())) failed = true;
    }
    void put(char c) {
        if (!failed && !text.push(c)) failed = true;
    }
    void number(std::uint64_t value) {
        char digits[24];
        const auto end = std::to_chars(digits, digits + sizeof digits, value).ptr;
        put(std::string_view(digits, static_cast<std::size_t>(end - digits)));
    }
};

// Length of the valid UTF-8 sequence at `at`, or 0.
inline std::size_t utf8_length(std::string_view s, std::size_t at) {
    const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(s[i]); };
    const unsigned lead = byte(at);
    if (lead < 0x80) return 1;
    std::size_t n = 0;
    unsigned low = 0x80, high = 0xBF;
    if (lead >= 0xC2 && lead <= 0xDF) n = 2;
    else if (lead >= 0xE0 && lead <= 0xEF) n = 3, low = lead == 0xE0 ? 0xA0 : 0x80, high = lead == 0xED ? 0x9F : 0xBF;
    else if (lead >= 0xF0 && lead <= 0xF4) n = 4, low = lead == 0xF0 ? 0x90 : 0x80, high = lead == 0xF4 ? 0x8F : 0xBF;
    else return 0;
    if (s.size() - at < n || byte(at + 1) < low || byte(at + 1) > high) return 0;
    for (std::size_t i = 2; i < n; ++i)
        if ((byte(at + i) & 0xC0) != 0x80) return 0;
    return n;
}

}  // namespace stone
