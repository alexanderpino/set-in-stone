// Minimal JSON reader and writer for card data and edits.
#pragma once

#include "stone/base.hpp"

namespace stone::json {

enum class Type : std::uint8_t { Null, Bool, Number, String, Array, Object };

inline constexpr int kMaxDepth = 512;
inline constexpr std::uint32_t kNone = 0xFFFF'FFFFu;

struct Value {
    Type type;
    bool boolean;
    double number;
    std::uint32_t key_start, key_length;        // into Document::strings
    std::uint32_t string_start, string_length;  // into Document::strings
    std::uint32_t first_child, next_sibling;    // value indices, or kNone
};

class Document;

// A view of one value. A missing value is falsy and every accessor on it is safe.
class Ref {
public:
    Ref() = default;
    Ref(const Document* document, std::uint32_t index) : document_(document), index_(index) {}

    explicit operator bool() const { return document_ != nullptr && index_ != kNone; }
    Type type() const;
    std::string_view str() const;
    std::string_view key() const;
    double number() const;
    bool boolean() const;
    Ref get(std::string_view name) const;
    Ref at(std::size_t position) const;
    Ref first() const;
    Ref next() const;
    std::size_t size() const;

private:
    const Value* value() const;
    const Document* document_ = nullptr;
    std::uint32_t index_ = kNone;
};

class Document {
public:
    explicit Document(Allocator allocator = default_allocator()) : values(allocator), strings(allocator) {}
    Ref root() const { return Ref(this, values.empty() ? kNone : 0); }

    Vec<Value> values;
    Text strings;
};

Expected<Document> parse(std::string_view text, Allocator allocator = default_allocator());

// Writes compact JSON. Failure is sticky; take() reports it.
class Writer {
public:
    explicit Writer(Allocator allocator = default_allocator()) : out_(allocator) {}
    void begin_object() { open('{'); }
    void end_object() { close('}'); }
    void begin_array() { open('['); }
    void end_array() { close(']'); }
    void key(std::string_view name);
    void string(std::string_view value);
    void number(std::uint64_t value);
    void boolean(bool value);
    void null();
    void raw(std::string_view json);  // an already encoded value
    Expected<Text> take();

private:
    void open(char c);
    void close(char c);
    void separate();
    void put(std::string_view bytes);
    void quoted(std::string_view value);
    Text out_;
    bool comma_ = false;
    bool failed_ = false;
};

}  // namespace stone::json
