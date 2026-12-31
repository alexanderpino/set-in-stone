// Helpers shared by the test files and the fuzzer.
#pragma once

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "stone/cards.hpp"
#include "stone/format.hpp"
#include "stone/json.hpp"
#include "stone/syntax.hpp"

namespace support {

inline std::string read_file(const std::string& path) {
    std::string out;
    if (std::FILE* file = std::fopen(path.c_str(), "rb")) {
        char buffer[4096];
        std::size_t got = 0;
        while ((got = std::fread(buffer, 1, sizeof buffer, file)) > 0) out.append(buffer, got);
        std::fclose(file);
    }
    std::string lf;  // a checkout may have turned LF into CRLF
    for (char c : out)
        if (c != '\r') lf += c;
    return lf;
}

inline std::string golden(const char* name) {
    return read_file(std::string(STONE_SOURCE_DIR) + "/tests/golden/" + name + ".stone");
}

inline const char* const kExamples[] = {"dash", "guard", "quest"};

inline std::string text_of(const stone::Text& text) { return std::string(stone::view(text)); }

// Empty when parsing or formatting failed; `ok` says which.
inline std::string formatted(std::string_view source, bool* ok = nullptr) {
    if (ok != nullptr) *ok = false;
    auto tree = stone::parse(source);
    if (!tree) return {};
    auto out = stone::format(*tree);
    if (!out) return {};
    if (ok != nullptr) *ok = true;
    return text_of(*out);
}

// Walks the tree from its root; each token must appear once and in order.
inline std::string leaves_of(const stone::Tree& tree) {
    std::string out;
    std::uint32_t next_token = 0;
    std::vector<std::pair<std::uint32_t, std::size_t>> open{{tree.root, 0}};
    while (!open.empty()) {
        const std::uint32_t node = open.back().first;
        const std::size_t at = open.back().second++;
        if (node >= tree.nodes.size() || open.size() > tree.nodes.size()) return "<bad node>";
        const auto children = tree.children_of(node);
        if (at >= children.size()) {
            open.pop_back();
        } else if (children[at] & stone::kNodeBit) {
            open.push_back({children[at] & ~stone::kNodeBit, 0});
        } else {
            if (children[at] != next_token++) return "<token out of order>";
            out += tree.token_text(tree.tokens[children[at]]);
        }
    }
    // the final EndOfFile token is not part of the tree
    return next_token + 1 == tree.tokens.size() ? out : "<tokens missing from the tree>";
}

inline std::vector<std::string> comments_of(const stone::Tree& tree) {
    std::vector<std::string> out;
    for (const stone::Token& token : tree.tokens) {
        if (token.kind != stone::Kind::Comment) continue;
        std::string text(tree.token_text(token));
        while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) text.pop_back();
        out.push_back(text);
    }
    return out;
}

inline std::string quote(std::string_view value) {
    std::string out = "\"";
    for (char c : value) {
        const auto byte = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (c == '\n') out += "\\n";
        else if (byte < 0x20) { char hex[8]; std::snprintf(hex, sizeof hex, "\\u%04x", byte); out += hex; }
        else out += c;
    }
    return out + "\"";
}

}  // namespace support
