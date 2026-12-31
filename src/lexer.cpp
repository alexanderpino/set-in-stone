#include "lexer.hpp"

#include "text.hpp"

namespace stone {
namespace {

constexpr std::string_view kKeywords[] = {
    "use",   "let",   "struct", "enum",       "state",    "fn",     "behavior", "flow",   "system",    "pub",
    "mut",   "if",    "else",   "match",      "for",      "in",     "while",    "loop",   "break",     "continue",
    "return", "wait", "race",   "sync",       "hold",     "checkpoint", "reads", "writes", "emits",    "requires",
    "ensures", "invariant", "true", "false",  "self"};

constexpr std::string_view kLongPunct[] = {"..", "->", "=>", "==", "!=", "<=", ">=", "+=",
                                           "-=", "*=", "/=", "&&", "||", "::"};
constexpr std::string_view kShortPunct = "()[]{},:.=<>+-*/%!&|?;@";

bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_ident_start(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
bool is_ident(char c) { return is_ident_start(c) || is_digit(c); }

bool valid_utf8(std::string_view s) {
    for (std::size_t i = 0; i < s.size();) {
        const std::size_t n = utf8_length(s, i);
        if (n == 0) return false;
        i += n;
    }
    return true;
}

struct Lexeme {
    Kind kind;
    std::size_t length;
};

Lexeme number(std::string_view s) {
    std::size_t n = 0;
    while (n < s.size() && is_digit(s[n])) ++n;
    Kind kind = Kind::Int;
    if (n + 1 < s.size() && s[n] == '.' && is_digit(s[n + 1])) {
        kind = Kind::Float;
        for (++n; n < s.size() && is_digit(s[n]);) ++n;
    }
    const std::size_t suffix_start = n;
    while (n < s.size() && is_ident(s[n])) ++n;
    const std::string_view suffix = s.substr(suffix_start, n - suffix_start);
    if (suffix.empty()) return {kind, n};
    if (suffix == "ms" || suffix == "s" || suffix == "min") return {Kind::DurationLit, n};
    if (suffix == "deg") return {Kind::AngleLit, n};
    return {Kind::Unknown, n};
}

Lexeme lexeme(std::string_view s) {
    const char c = s[0];
    if (s.substr(0, 3) == "\xEF\xBB\xBF") return {Kind::Whitespace, 3};
    if (c == '\n') return {Kind::Newline, 1};
    if (c == ' ' || c == '\t' || c == '\r') {
        std::size_t n = 1;
        while (n < s.size() && (s[n] == ' ' || s[n] == '\t' || s[n] == '\r')) ++n;
        return {Kind::Whitespace, n};
    }
    if (s.substr(0, 2) == "//") {
        std::size_t n = s.find('\n');
        if (n == std::string_view::npos) n = s.size();
        if (s[n - 1] == '\r') --n;
        return {valid_utf8(s.substr(0, n)) ? Kind::Comment : Kind::Unknown, n};
    }
    if (s.substr(0, 2) == "/*") {  // not Stone; kept as trivia and reported by the parser
        const std::size_t close = s.find("*/", 2);
        return {Kind::Comment, close == std::string_view::npos ? s.size() : close + 2};
    }
    if (c == '"') {
        std::size_t n = 1;
        bool known = true;  // escapes are `\"`, `\\`, `\n` and `\t`
        while (n < s.size() && s[n] != '\n') {
            if (s[n] == '\\' && n + 1 < s.size() && s[n + 1] != '\n') {
                known = known && std::string_view("\"\\nt").find(s[n + 1]) != std::string_view::npos;
                n += 2;
                continue;
            }
            if (s[n++] == '"') return {known && valid_utf8(s.substr(0, n)) ? Kind::String : Kind::Unknown, n};
        }
        return {Kind::Unknown, n};
    }
    if (is_digit(c)) return number(s);
    if (is_ident_start(c)) {
        std::size_t n = 1;
        while (n < s.size() && is_ident(s[n])) ++n;
        for (std::string_view keyword : kKeywords)
            if (s.substr(0, n) == keyword) return {Kind::Keyword, n};
        return {Kind::Ident, n};
    }
    for (std::string_view punct : kLongPunct)
        if (s.substr(0, 2) == punct) return {Kind::Punct, 2};
    if (kShortPunct.find(c) != std::string_view::npos) return {Kind::Punct, 1};
    const std::size_t n = utf8_length(s, 0);
    return {Kind::Unknown, n == 0 ? 1 : n};
}

}  // namespace

bool lex(Tree& tree, std::uint32_t begin, std::uint32_t end) {
    const std::string_view all(tree.text.data(), end);
    std::uint32_t at = begin;
    while (at < end) {
        const Lexeme next = lexeme(all.substr(at));
        if (!tree.tokens.push({at, static_cast<std::uint32_t>(next.length), next.kind})) return false;
        at += static_cast<std::uint32_t>(next.length);
    }
    return tree.tokens.push({end, 0, Kind::EndOfFile});
}

}  // namespace stone
