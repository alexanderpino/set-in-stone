// The card model's view of the tree: lists, elements, ids and field slots.
// Output (cards.cpp) and edits (edits.cpp) both go through here, so their ids agree.
#pragma once

#include "stone/cards.hpp"
#include "format.hpp"
#include "text.hpp"

namespace stone::cards {

inline constexpr std::uint32_t kNone = 0xFFFF'FFFFu;
inline constexpr std::uint32_t kStepInlineStatementLimit = 3;
inline constexpr std::uint32_t kMaxConditions = 64;

inline bool is_list(Kind k) { return k == Kind::SourceFile || k == Kind::Block || k == Kind::ArmList; }
inline bool is_arm(Kind k) { return k == Kind::MatchArm || k == Kind::RaceArm; }

// Read-only questions about a tree.
struct View {
    const Tree& tree;

    Kind kind(std::uint32_t node) const { return tree.nodes[node].kind; }
    std::uint32_t count(std::uint32_t node) const { return tree.nodes[node].child_count; }
    std::uint32_t child(std::uint32_t node, std::uint32_t i) const { return tree.children_of(node)[i]; }
    bool is_node(std::uint32_t c) const { return (c & kNodeBit) != 0; }
    static std::uint32_t node_of(std::uint32_t c) { return c & ~kNodeBit; }
    std::string_view text(std::uint32_t c) const {
        return is_node(c) ? std::string_view() : tree.token_text(tree.tokens[c]);
    }
    Kind child_kind(std::uint32_t c) const { return is_node(c) ? kind(node_of(c)) : tree.tokens[c].kind; }
    bool significant(std::uint32_t c) const {
        if (is_node(c)) return true;
        const Kind k = tree.tokens[c].kind;
        return k != Kind::Whitespace && k != Kind::Newline && k != Kind::Comment && k != Kind::EndOfFile;
    }

    // Position of the first child node (not an annotation) at or after `from`, or kNone.
    std::uint32_t node_position(std::uint32_t node, std::uint32_t from = 0) const {
        for (std::uint32_t i = from; i < count(node); ++i)
            if (is_node(child(node, i)) && child_kind(child(node, i)) != Kind::Annotation) return i;
        return kNone;
    }
    std::uint32_t last_node_position(std::uint32_t node) const {
        for (std::uint32_t i = count(node); i > 0; --i)
            if (is_node(child(node, i - 1))) return i - 1;
        return kNone;
    }
    std::uint32_t position_of_kind(std::uint32_t node, Kind k) const {
        for (std::uint32_t i = 0; i < count(node); ++i)
            if (is_node(child(node, i)) && child_kind(child(node, i)) == k) return i;
        return kNone;
    }
    std::uint32_t find(std::uint32_t node, Kind k) const {
        const std::uint32_t i = position_of_kind(node, k);
        return i == kNone ? kNone : node_of(child(node, i));
    }
    std::uint32_t position_of_text(std::uint32_t node, std::string_view t, std::uint32_t from = 0) const {
        for (std::uint32_t i = from; i < count(node); ++i)
            if (!is_node(child(node, i)) && text(child(node, i)) == t) return i;
        return kNone;
    }
    std::uint32_t position_of_name(std::uint32_t node, std::uint32_t from = 0) const {
        for (std::uint32_t i = from; i < count(node); ++i)
            if (!is_node(child(node, i)) && tree.tokens[child(node, i)].kind == Kind::Ident) return i;
        return kNone;
    }
    std::string_view name_of(std::uint32_t node) const {
        const std::uint32_t i = position_of_name(node);
        return i == kNone ? std::string_view() : text(child(node, i));
    }
    // The last token text in a subtree, e.g. the variant in `Mode::Chase`.
    std::string_view last_name(std::uint32_t node) const {
        for (std::uint32_t i = count(node); i > 0; --i) {
            const std::uint32_t c = child(node, i - 1);
            if (!is_node(c) && tree.tokens[c].kind == Kind::Ident) return text(c);
        }
        return {};
    }

    // Element positions of a list.
    [[nodiscard]] bool elements(std::uint32_t list, Vec<std::uint32_t>& positions) const {
        for (std::uint32_t i = 0; i < count(list); ++i)
            if (is_node(child(list, i)) && !positions.push(i)) return false;
        return true;
    }
    // The lists below a node, in document order, without looking inside them.
    [[nodiscard]] bool sublists(std::uint32_t node, Vec<std::uint32_t>& out) const {
        for (std::uint32_t c : tree.children_of(node)) {
            if (!is_node(c)) continue;
            if (is_list(kind(node_of(c)))) {
                if (!out.push(node_of(c))) return false;
            } else if (!sublists(node_of(c), out)) {
                return false;
            }
        }
        return true;
    }

    // Where a comment trailing the text before `at` ends; `at` when there is none.
    std::uint32_t trailing_end(std::uint32_t list, std::uint32_t at) const {
        std::uint32_t end = at;
        for (std::uint32_t i = at; i < count(list); ++i) {
            const std::uint32_t c = child(list, i);
            if (is_node(c)) break;
            const Kind k = tree.tokens[c].kind;
            if (k == Kind::Comment || text(c) == ",") end = i + 1;
            else if (k != Kind::Whitespace) break;
        }
        return end;
    }
    // Whether the trivia from `at` holds a blank line before the next comment or token.
    bool blank_at(std::uint32_t list, std::uint32_t at) const {
        int newlines = 0;
        for (std::uint32_t i = at; i < count(list); ++i) {
            const std::uint32_t c = child(list, i);
            if (is_node(c)) break;
            const Kind k = tree.tokens[c].kind;
            if (k == Kind::Newline) ++newlines;
            else if (k != Kind::Whitespace) break;
        }
        return newlines > 1;
    }

    std::uint32_t annotation(std::uint32_t element, std::string_view name) const {
        for (std::uint32_t c : tree.children_of(element))
            if (is_node(c) && kind(node_of(c)) == Kind::Annotation && name_of(node_of(c)) == name) return node_of(c);
        return kNone;
    }
};

// A named place in the tree that an edit can replace: children [from, to) of `node`.
struct Slot {
    char name[16];
    std::uint32_t node, from, to;
};

struct Slots {
    Vec<Slot> list;
    bool failed = false;
    explicit Slots(Allocator allocator) : list(allocator) {}
    void add(std::string_view name, std::uint32_t node, std::uint32_t position, std::uint32_t length = 1) {
        if (position == kNone) return;
        Slot slot{};
        name.copy(slot.name, sizeof slot.name - 1);
        slot.node = node;
        slot.from = position;
        slot.to = position + length;
        if (!list.push(slot)) failed = true;
    }
    const Slot* find(std::string_view name) const {
        for (const Slot& slot : list)
            if (name == slot.name) return &slot;
        return nullptr;
    }
};

// The expression a statement or arm is about, or kNone.
std::uint32_t head_of(const View& v, std::uint32_t element);
// The `wait` a head stands for: itself or the sole argument of a variant.
std::uint32_t wait_of(const View& v, std::uint32_t head);
// The fields an edit can set on an element.
void slots_of(const View& v, std::uint32_t element, Slots& out);

}  // namespace stone::cards
