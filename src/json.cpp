#include "stone/json.hpp"

#include <cstdlib>

#include "text.hpp"

namespace stone {

Allocator default_allocator() {
    return {[](void*, void* block, std::size_t, std::size_t new_size) -> void* {
                if (new_size == 0) {
                    std::free(block);
                    return nullptr;
                }
                return std::realloc(block, new_size);
            },
            nullptr};
}

namespace json {

const Value* Ref::value() const { return *this ? &document_->values[index_] : nullptr; }
Type Ref::type() const { return *this ? value()->type : Type::Null; }
std::string_view Ref::str() const {
    if (type() != Type::String) return {};
    return {document_->strings.data() + value()->string_start, value()->string_length};
}
std::string_view Ref::key() const {
    if (!*this) return {};
    return {document_->strings.data() + value()->key_start, value()->key_length};
}
double Ref::number() const { return type() == Type::Number ? value()->number : 0; }
bool Ref::boolean() const { return type() == Type::Bool && value()->boolean; }
Ref Ref::first() const { return *this ? Ref(document_, value()->first_child) : Ref(); }
Ref Ref::next() const { return *this ? Ref(document_, value()->next_sibling) : Ref(); }
Ref Ref::get(std::string_view name) const {
    if (type() != Type::Object) return {};
    for (Ref child = first(); child; child = child.next())
        if (child.key() == name) return child;
    return {};
}
Ref Ref::at(std::size_t position) const {
    Ref child = first();
    while (child && position-- > 0) child = child.next();
    return child;
}
std::size_t Ref::size() const {
    std::size_t count = 0;
    for (Ref child = first(); child; child = child.next()) ++count;
    return count;
}

namespace {

class Reader {
public:
    Reader(std::string_view text, Document& out) : text_(text), out_(out) {}

    bool document() {
        std::uint32_t root = 0;
        skip_space();
        if (!value(root, 0)) return false;
        skip_space();
        return at_ == text_.size();
    }
    bool out_of_memory() const { return oom_; }

private:
    void skip_space() {
        while (at_ < text_.size() && (text_[at_] == ' ' || text_[at_] == '\t' || text_[at_] == '\r' || text_[at_] == '\n'))
            ++at_;
    }
    bool eat(char c) {
        skip_space();
        if (at_ >= text_.size() || text_[at_] != c) return false;
        ++at_;
        return true;
    }
    bool word(std::string_view w) {
        if (text_.substr(at_, w.size()) != w) return false;
        at_ += w.size();
        return true;
    }
    bool add(Type type, std::uint32_t& index) {
        Value v{};
        v.type = type;
        v.first_child = v.next_sibling = kNone;
        index = static_cast<std::uint32_t>(out_.values.size());
        if (!out_.values.push(v)) oom_ = true;
        return !oom_;
    }
    bool value(std::uint32_t& index, int depth) {
        skip_space();
        if (at_ >= text_.size() || depth > kMaxDepth) return false;
        const char c = text_[at_];
        if (c == '{' || c == '[') return container(index, depth, c == '{');
        if (c == '"') {
            std::uint32_t start = 0, length = 0;
            if (!string(start, length) || !add(Type::String, index)) return false;
            out_.values[index].string_start = start;
            out_.values[index].string_length = length;
            return true;
        }
        if (word("null")) return add(Type::Null, index);
        if (word("true") || word("false")) {
            const bool truth = text_[at_ - 2] == 'u';
            if (!add(Type::Bool, index)) return false;
            out_.values[index].boolean = truth;
            return true;
        }
        return number(index);
    }
    bool container(std::uint32_t& index, int depth, bool object) {
        ++at_;
        if (!add(object ? Type::Object : Type::Array, index)) return false;
        const char close = object ? '}' : ']';
        if (eat(close)) return true;
        std::uint32_t previous = kNone;
        for (;;) {
            std::uint32_t key_start = 0, key_length = 0;
            if (object) {
                skip_space();
                if (at_ >= text_.size() || text_[at_] != '"' || !string(key_start, key_length) || !eat(':')) return false;
            }
            std::uint32_t child = 0;
            if (!value(child, depth + 1)) return false;
            out_.values[child].key_start = key_start;
            out_.values[child].key_length = key_length;
            if (previous == kNone) out_.values[index].first_child = child;
            else out_.values[previous].next_sibling = child;
            previous = child;
            if (eat(close)) return true;
            if (!eat(',')) return false;
        }
    }
    bool digits() {
        const std::size_t begin = at_;
        while (at_ < text_.size() && text_[at_] >= '0' && text_[at_] <= '9') ++at_;
        return at_ > begin;
    }
    bool number(std::uint32_t& index) {
        const std::size_t begin = at_;
        word("-");
        if (!word("0") && !digits()) return false;
        if (word(".") && !digits()) return false;
        if (word("e") || word("E")) {
            if (!word("+")) word("-");
            if (!digits()) return false;
        }
        double result = 0;
        const auto parsed = std::from_chars(text_.data() + begin, text_.data() + at_, result);
        if (parsed.ec != std::errc() || !add(Type::Number, index)) return false;
        out_.values[index].number = result;
        return true;
    }
    bool hex4(std::uint32_t& out) {
        if (text_.size() - at_ < 4) return false;
        const auto parsed = std::from_chars(text_.data() + at_, text_.data() + at_ + 4, out, 16);
        if (parsed.ec != std::errc() || parsed.ptr != text_.data() + at_ + 4) return false;
        at_ += 4;
        return true;
    }
    bool escape(TextOut& out) {
        if (at_ >= text_.size()) return false;
        const char c = text_[at_++];
        switch (c) {
            case '"': case '\\': case '/': out.put(c); return true;
            case 'b': out.put('\b'); return true;
            case 'f': out.put('\f'); return true;
            case 'n': out.put('\n'); return true;
            case 'r': out.put('\r'); return true;
            case 't': out.put('\t'); return true;
            case 'u': break;
            default: return false;
        }
        std::uint32_t code = 0;
        if (!hex4(code) || (code >= 0xDC00 && code <= 0xDFFF)) return false;
        if (code >= 0xD800 && code <= 0xDBFF) {
            std::uint32_t low = 0;
            if (!word("\\u") || !hex4(low) || low < 0xDC00 || low > 0xDFFF) return false;
            code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
        }
        const auto tail = [&](unsigned shift) { out.put(static_cast<char>(0x80 | ((code >> shift) & 0x3F))); };
        if (code < 0x80) {
            out.put(static_cast<char>(code));
        } else if (code < 0x800) {
            out.put(static_cast<char>(0xC0 | (code >> 6)));
            tail(0);
        } else if (code < 0x10000) {
            out.put(static_cast<char>(0xE0 | (code >> 12)));
            tail(6), tail(0);
        } else {
            out.put(static_cast<char>(0xF0 | (code >> 18)));
            tail(12), tail(6), tail(0);
        }
        return true;
    }
    bool string(std::uint32_t& start, std::uint32_t& length) {
        ++at_;
        start = static_cast<std::uint32_t>(out_.strings.size());
        TextOut out{out_.strings};
        while (at_ < text_.size()) {
            const char c = text_[at_];
            if (c == '"') {
                ++at_;
                length = static_cast<std::uint32_t>(out_.strings.size()) - start;
                oom_ = oom_ || out.failed;
                return !oom_;
            }
            if (static_cast<unsigned char>(c) < 0x20) return false;
            if (c == '\\') {
                ++at_;
                if (!escape(out)) return false;
                continue;
            }
            const std::size_t n = utf8_length(text_, at_);
            if (n == 0) return false;
            out.put(text_.substr(at_, n));
            at_ += n;
        }
        return false;
    }

    std::string_view text_;
    Document& out_;
    std::size_t at_ = 0;
    bool oom_ = false;
};

}  // namespace

Expected<Document> parse(std::string_view text, Allocator allocator) {
    if (text.size() >= kNone) return Error{ErrorCode::InputTooLarge, "JSON too large"};
    Document document(allocator);
    Reader reader(text, document);
    if (!reader.document()) {
        if (reader.out_of_memory()) return kOutOfMemory;
        return Error{ErrorCode::BadJson, "malformed JSON"};
    }
    return document;
}

void Writer::put(std::string_view bytes) {
    if (!failed_ && !out_.append(bytes.data(), bytes.size())) failed_ = true;
}
void Writer::separate() {
    if (comma_) put(",");
    comma_ = true;
}
void Writer::open(char c) {
    separate();
    put({&c, 1});
    comma_ = false;
}
void Writer::close(char c) {
    put({&c, 1});
    comma_ = true;
}
void Writer::quoted(std::string_view value) {
    static constexpr char kHex[] = "0123456789abcdef";
    put("\"");
    for (std::size_t i = 0; i < value.size();) {
        const auto c = static_cast<unsigned char>(value[i]);
        const std::size_t n = utf8_length(value, i);
        if (n == 0) {
            put("\xEF\xBF\xBD");  // the output must stay valid UTF-8
            ++i;
            continue;
        }
        if (c == '"') put("\\\"");
        else if (c == '\\') put("\\\\");
        else if (c == '\n') put("\\n");
        else if (c == '\t') put("\\t");
        else if (c == '\r') put("\\r");
        else if (c < 0x20) {
            const char escaped[] = {'\\', 'u', '0', '0', kHex[c >> 4], kHex[c & 15]};
            put({escaped, sizeof escaped});
        } else {
            put(value.substr(i, n));
        }
        i += n;
    }
    put("\"");
}
void Writer::key(std::string_view name) {
    separate();
    quoted(name);
    put(":");
    comma_ = false;
}
void Writer::string(std::string_view value) {
    separate();
    quoted(value);
}
void Writer::number(std::uint64_t value) {
    separate();
    char digits[24];
    const auto end = std::to_chars(digits, digits + sizeof digits, value).ptr;
    put({digits, static_cast<std::size_t>(end - digits)});
}
void Writer::boolean(bool value) {
    separate();
    put(value ? "true" : "false");
}
void Writer::null() {
    separate();
    put("null");
}
void Writer::raw(std::string_view json) {
    separate();
    put(json);
}
Expected<Text> Writer::take() {
    if (failed_) return kOutOfMemory;
    return std::move(out_);
}

}  // namespace json
}  // namespace stone
