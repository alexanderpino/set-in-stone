// Shared by the checker's translation units.
#pragma once

#include <chrono>
#include <initializer_list>

#include "stone/check.hpp"
#include "../text.hpp"

namespace stone::checking {

// ---- reading the tree ----

inline bool is_node(std::uint32_t child) { return (child & kNodeBit) != 0; }
inline std::uint32_t node_of(std::uint32_t child) { return child & ~kNodeBit; }

inline bool significant(const Tree& tree, std::uint32_t child) {
    if (is_node(child)) return true;
    const Token& t = tree.tokens[child];
    if (t.kind == Kind::Whitespace || t.kind == Kind::Newline || t.kind == Kind::Comment || t.kind == Kind::EndOfFile)
        return false;
    return tree.token_text(t) != ",";
}

// The significant children of a node, one at a time.
struct Children {
    const Tree& tree;
    std::uint32_t node;
    std::uint32_t at = 0;
    bool next(std::uint32_t& child) {
        const auto all = tree.children_of(node);
        while (at < all.size()) {
            child = all[at++];
            if (significant(tree, child)) return true;
        }
        return false;
    }
};

inline Kind kind_of(const Tree& tree, std::uint32_t node) { return tree.nodes[node].kind; }

// The nth child that is a node, annotations aside.
inline std::uint32_t node_child(const Tree& tree, std::uint32_t node, std::uint32_t n = 0) {
    Children c{tree, node};
    for (std::uint32_t child; c.next(child);)
        if (is_node(child) && kind_of(tree, node_of(child)) != Kind::Annotation && n-- == 0) return node_of(child);
    return kNoIndex;
}
inline std::uint32_t find_child(const Tree& tree, std::uint32_t node, Kind kind) {
    Children c{tree, node};
    for (std::uint32_t child; c.next(child);)
        if (is_node(child) && kind_of(tree, node_of(child)) == kind) return node_of(child);
    return kNoIndex;
}
// Token index of the first child token with this text, or kNoIndex.
inline std::uint32_t find_token(const Tree& tree, std::uint32_t node, std::string_view text) {
    Children c{tree, node};
    for (std::uint32_t child; c.next(child);)
        if (!is_node(child) && tree.token_text(tree.tokens[child]) == text) return child;
    return kNoIndex;
}
inline std::uint32_t name_token(const Tree& tree, std::uint32_t node) {
    // in a header `host`, `component`, `event`, `asset`, `command` and `task` are ordinary words before the name
    const Kind kind = kind_of(tree, node);
    bool skip = kind == Kind::HostItem || kind == Kind::ComponentItem || kind == Kind::EventItem ||
                kind == Kind::AssetItem || kind == Kind::CommandItem || kind == Kind::TaskItem;
    Children c{tree, node};
    for (std::uint32_t child; c.next(child);) {
        if (is_node(child) || tree.tokens[child].kind != Kind::Ident) continue;
        if (!skip) return child;
        skip = false;
    }
    return kNoIndex;
}
inline std::string_view token_name(const Tree& tree, std::uint32_t token) {
    return token == kNoIndex ? std::string_view() : tree.token_text(tree.tokens[token]);
}
inline std::string_view name_of(const Tree& tree, std::uint32_t node) { return token_name(tree, name_token(tree, node)); }

struct Range {
    std::uint32_t start = 0, end = 0;
};
inline Range token_range(const Tree& tree, std::uint32_t token) {
    const Token& t = tree.tokens[token];
    return {t.offset, t.offset + t.length};
}
// From the first to the last significant token of a subtree. Depth is bounded by the parser.
inline Range node_range(const Tree& tree, std::uint32_t node) {
    Range r{kNoIndex, 0};
    Children c{tree, node};
    for (std::uint32_t child; c.next(child);) {
        const Range part = is_node(child) ? node_range(tree, node_of(child)) : token_range(tree, child);
        if (part.start < r.start) r.start = part.start;
        if (part.end > r.end) r.end = part.end;
    }
    if (r.start == kNoIndex) r = {0, 0};
    return r;
}

// ---- lookup ----

inline std::uint64_t hash_of(std::string_view text, std::uint64_t seed = 0) {
    std::uint64_t h = 0xCBF29CE484222325ull ^ (seed * 0x9E3779B97F4A7C15ull);
    for (char ch : text) h = (h ^ static_cast<unsigned char>(ch)) * 0x100000001B3ull;
    return h;
}

// Spreads a hash over all its bits (splitmix64).
inline std::uint64_t mixed(std::uint64_t h) {
    h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ull;
    h = (h ^ (h >> 27)) * 0x94D049BB133111EBull;
    return h ^ (h >> 31);
}

// A multimap from a hash to indexes, newest first. Only the latest entries can be taken out again.
class HashIndex {
public:
    // The seed differs per run and only picks buckets, so names made to share one cannot be chosen beforehand;
    // what a lookup finds, and in which order, does not depend on it.
    explicit HashIndex(Allocator allocator)
        : heads_(allocator), entries_(allocator),
          seed_(mixed(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(this)) ^
                      static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()))) {}
    [[nodiscard]] bool add(std::uint64_t hash, std::uint32_t value) {
        if (entries_.size() >= heads_.size() && !grow()) return false;
        const std::size_t bucket = bucket_of(hash);
        if (!entries_.push({hash, value, heads_[bucket]})) return false;
        heads_[bucket] = static_cast<std::uint32_t>(entries_.size() - 1);
        return true;
    }
    // Calls `visit(value)` for each entry of `hash` until it answers true.
    template <class Visit>
    bool any(std::uint64_t hash, Visit visit) const {
        if (heads_.empty()) return false;
        for (std::uint32_t i = heads_[bucket_of(hash)]; i != kNoIndex; i = entries_[i].next)
            if (entries_[i].hash == hash && visit(entries_[i].value)) return true;
        return false;
    }
    std::size_t size() const { return entries_.size(); }
    void truncate(std::size_t count) {
        while (entries_.size() > count) {
            heads_[bucket_of(entries_.back().hash)] = entries_.back().next;
            entries_.pop();
        }
    }

private:
    struct Entry {
        std::uint64_t hash;
        std::uint32_t value, next;
    };
    std::size_t bucket_of(std::uint64_t hash) const { return mixed(hash ^ seed_) & (heads_.size() - 1); }
    bool grow() {
        const std::size_t wanted = heads_.empty() ? 64 : heads_.size() * 2;
        if (!heads_.reserve(wanted)) return false;  // the old table stays usable
        heads_.clear();
        for (std::size_t i = 0; i < wanted; ++i)
            if (!heads_.push(kNoIndex)) return false;
        for (std::size_t i = 0; i < entries_.size(); ++i) {
            const std::size_t bucket = bucket_of(entries_[i].hash);
            entries_[i].next = heads_[bucket];
            heads_[bucket] = static_cast<std::uint32_t>(i);
        }
        return true;
    }
    Vec<std::uint32_t> heads_;
    Vec<Entry> entries_;
    std::uint64_t seed_;
};

// ---- builtins ----

enum class Builtin : std::uint32_t {
    None, Some, Ok, Err, Min, Max, Now, Alive, Random, Near, All, Dt, Seconds, Dot, Cross, Length, Distance, Normalize,
    Lerp, Slerp, Rotate, ToF32, ToU32, ToI32, ToI64, ToU64, ToF64, Len, Push, RemoveAt, Clear, TimeZero, DurationZero
};

// ---- the checker ----

struct Place {
    std::uint32_t file, start, end;
};

struct Fix {
    std::uint32_t start = 0, end = 0;
    std::string_view text;
    const char* confidence = nullptr;
};

struct Checker {
    CheckedModule& m;
    bool oom = false;

    // types.cpp
    bool setup_types();
    TypeId intern(TypeKind kind, TypeId a = kNoIndex, TypeId b = kNoIndex, std::uint32_t count = 0,
                  std::uint32_t decl = kNoIndex);
    static TypeId basic(TypeKind kind) { return static_cast<TypeId>(kind); }
    TypeId new_var(std::uint8_t constraint = 0);
    TypeId resolve(TypeId t) const;
    TypeKind kind(TypeId t) const { return m.types[resolve(t)].kind; }
    const Type& type(TypeId t) const { return m.types[resolve(t)]; }
    bool unify(TypeId x, TypeId y);
    bool unify_bounded(TypeId x, TypeId y, int depth, int& steps);
    bool occurs(TypeId var, TypeId in);
    // Marks a type as seen in the current round; false when it already was.
    bool visit(TypeId t);
    std::uint32_t visit_round = 0;
    Vec<std::uint32_t> marks{m.allocator};
    Vec<TypeId> pending{m.allocator};
    HashIndex type_index{m.allocator};
    HashIndex decl_index{m.allocator};
    HashIndex member_index{m.allocator};
    HashIndex error_index{m.allocator};  // diagnostics by place
    bool assignable(TypeId from, TypeId to);
    bool is_integer(TypeId t) const;
    bool is_float(TypeId t) const;
    bool is_numeric(TypeId t) const { return is_integer(t) || is_float(t); }
    void type_name(TypeId t, Text& out, int depth = 0) const;
    bool storable(TypeId t, int depth = 0);
    // Bytes and alignment as in ARCHITECTURE.md section 1; false for a type that contains itself.
    bool layout(TypeId t, std::uint32_t& size, std::uint32_t& align, int depth = 0);
    bool compute_layout(TypeId t, std::uint32_t& size, std::uint32_t& align, int depth);
    bool compute_storable(TypeId t, int depth);
    // Both answers per type, so that structs sharing field types are walked once.
    struct TypeFacts {
        std::uint32_t size;
        std::uint8_t align, layout_state, storable_state;  // state: 0 unknown, 1 being computed, 2 yes, 3 no
    };
    Vec<TypeFacts> facts{m.allocator};
    TypeFacts* facts_of(TypeId t);

    // diagnostics (check.cpp)
    void report(const char* code, Place at, std::initializer_list<std::string_view> message, Fix fix = {},
                const char* hint = nullptr, Place declared = {0, 0, 0});
    bool has_error_at(std::uint32_t file, std::uint32_t start) const;
    Place place(std::uint32_t file, std::uint32_t node) const {
        const Range r = node_range(m.files[file]->tree, node);
        return {file, r.start, r.end};
    }
    Place name_place(const Decl& d) const { return {d.file, d.name_start, d.name_end}; }

    // declare.cpp
    void declare_all();
    // One error per missing section of a file, with the `use` fix.
    void report_missing_use(std::uint32_t file, Range at, std::uint32_t decl);
    Vec<std::uint64_t> said{m.allocator};  // causes already reported once per file
    bool first_time(std::uint64_t cause);
    [[nodiscard]] bool add_member(std::uint32_t decl, const Member& member);
    std::uint32_t find_decl(std::string_view name, std::uint32_t from_file, std::uint32_t* hidden = nullptr) const;
    std::uint32_t find_member(const Decl& d, std::string_view name) const;
    // How many `Option`, `Result` and `List` a written type wraps in one another.
    int nesting(TypeId t) const;
    // `variables` binds the type names of `enum E` parameters.
    TypeId type_from(std::uint32_t file, std::uint32_t type_node);
    void check_annotations(std::uint32_t file, std::uint32_t node);

    // body.cpp
    void check_bodies();
    Vec<std::uint32_t> failed_routines{m.allocator};  // routines with a type error: their flow is not analysed

    // flow.cpp
    void check_flow();
};

}  // namespace stone::checking
