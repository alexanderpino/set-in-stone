// The only writer of Stone source. It emits the tree's tokens and decides the whitespace (D5).
#include "format.hpp"

#include "text.hpp"

namespace stone {
namespace {

constexpr int kIndentWidth = 4;
constexpr std::uint32_t kNone = 0xFFFF'FFFFu;

enum class Break : std::uint8_t {
    Soft,   // a newline if the source had one, else the usual spacing
    Line,   // always a newline
    Space,  // one space
    Glue,   // nothing
};

// What goes before the next token.
struct Gap {
    Break mode;
    int indent;          // of the token, when it starts a line
    int comment_indent;  // of a comment on its own line in this gap
    bool blank_ok;       // a blank line may be kept
};

class Formatter {
public:
    explicit Formatter(const Tree& tree, Text& out) : tree_(tree), out_{out} {}

    bool failed() const { return out_.failed; }
    bool wrote_anything() const { return emitted_; }

    void range(std::uint32_t node, std::uint32_t from, std::uint32_t to, int base, int cont) {
        const Kind kind = tree_.nodes[node].kind;
        const auto children = tree_.children_of(node);
        const bool multiline = kind == Kind::MemberList && has_break(node);
        int child_base = base, child_cont = cont;
        int group = -1;  // line indent of the `(`, `[` or `<` once seen
        for (std::uint32_t i = from; i < to; ++i) {
            const std::uint32_t child = children[i];
            if (!(child & kNodeBit)) {
                const Token& t = tree_.tokens[child];
                if (t.kind == Kind::Newline) ++newlines_;
                else if (t.kind == Kind::Comment) comment(t);
                if (is_trivia(t.kind) || t.kind == Kind::EndOfFile) continue;
                if (dropped_comma(kind, multiline, children, i)) continue;
                token(t, kind);
                const std::string_view text = tree_.token_text(t);
                if ((text == "(" || text == "[") && is_group(kind)) {
                    group = line_indent_;
                    child_base = next_is_newline(children, i + 1) ? group + 1 : group;
                    child_cont = group + 1;
                }
            } else {
                const std::uint32_t inner = child & ~kNodeBit;
                const Kind k = tree_.nodes[inner].kind;
                if (kind == Kind::SourceFile) range(inner, 0, tree_.nodes[inner].child_count, 0, 1);
                else if (kind == Kind::Block || kind == Kind::ArmList || (kind == Kind::MemberList && multiline))
                    range(inner, 0, tree_.nodes[inner].child_count, base + 1, base + 2);
                else if (k == Kind::EffectClause || k == Kind::RequiresClause || k == Kind::EnsuresClause)
                    range(inner, 0, tree_.nodes[inner].child_count, base + 1, base + 2);
                else
                    range(inner, 0, tree_.nodes[inner].child_count, child_base, child_cont);
            }
            gap_ = gap_after(node, kind, multiline, i, to, base, cont, group);
        }
    }

private:
    static bool is_trivia(Kind k) { return k == Kind::Whitespace || k == Kind::Newline || k == Kind::Comment; }
    static bool is_group(Kind k) {
        return k == Kind::ArgList || k == Kind::ParamList || k == Kind::ParenExpr || k == Kind::ListExpr ||
               k == Kind::IndexExpr || k == Kind::EffectClause || k == Kind::Annotation || k == Kind::VariantDecl ||
               k == Kind::Pattern;
    }
    static bool is_clause(Kind k) {
        return k == Kind::EffectClause || k == Kind::RequiresClause || k == Kind::EnsuresClause;
    }
    std::string_view child_text(std::uint32_t child) const {
        return (child & kNodeBit) ? std::string_view() : tree_.token_text(tree_.tokens[child]);
    }
    Kind child_kind(std::uint32_t child) const {
        return (child & kNodeBit) ? tree_.nodes[child & ~kNodeBit].kind : tree_.tokens[child].kind;
    }
    // The next child that is not trivia or a comma, or kNone.
    std::uint32_t following(std::span<const std::uint32_t> children, std::uint32_t i) const {
        for (++i; i < children.size(); ++i) {
            const std::uint32_t c = children[i];
            if (c & kNodeBit) return c;
            if (!is_trivia(tree_.tokens[c].kind) && tree_.tokens[c].kind != Kind::EndOfFile && child_text(c) != ",") return c;
        }
        return kNone;
    }
    bool next_is_newline(std::span<const std::uint32_t> children, std::uint32_t i) const {
        for (; i < children.size(); ++i) {
            const std::uint32_t c = children[i];
            if (c & kNodeBit) return false;
            if (tree_.tokens[c].kind == Kind::Newline) return true;
            if (!is_trivia(tree_.tokens[c].kind)) return false;
        }
        return false;
    }
    bool has_break(std::uint32_t node) const {
        for (std::uint32_t c : tree_.children_of(node)) {
            if (c & kNodeBit) {
                if (has_break(c & ~kNodeBit)) return true;
            } else if (tree_.tokens[c].kind == Kind::Newline || tree_.tokens[c].kind == Kind::Comment) {
                return true;
            }
        }
        return false;
    }
    bool dropped_comma(Kind parent, bool multiline, std::span<const std::uint32_t> children, std::uint32_t i) const {
        if (child_text(children[i]) != ",") return false;
        if (parent == Kind::ArmList || (parent == Kind::MemberList && multiline)) return true;
        const std::uint32_t next = following(children, i);
        if (next == kNone) return false;
        const std::string_view t = child_text(next);
        return t == ")" || t == "]" || t == "}" || t == ">";
    }

    Gap gap_after(std::uint32_t node, Kind kind, bool multiline, std::uint32_t i, std::uint32_t to, int base, int cont,
                  int group) const {
        const auto children = tree_.children_of(node);
        const std::uint32_t current = children[i];
        const std::uint32_t next = i + 1 < to ? following(children, i) : kNone;
        const std::string_view text = child_text(current);
        const std::string_view next_text = next == kNone ? std::string_view() : child_text(next);
        const Gap soft{Break::Soft, cont, cont, false};

        if (kind == Kind::SourceFile) return {Break::Line, base, base, true};
        if (kind == Kind::Block || kind == Kind::ArmList || (kind == Kind::MemberList && multiline)) {
            if (next_text == "}") {
                if (text == "{") return {Break::Glue, base, base + 1, false};
                return {Break::Line, base, base + 1, false};
            }
            return {Break::Line, base + 1, base + 1, true};
        }
        if (kind == Kind::MemberList) {
            if (text == "{" && next_text == "}") return {Break::Glue, base, base, false};
            if (text == "{" || next_text == "}") return {Break::Space, base, base, false};
            return next_text == "," ? Gap{Break::Glue, cont, cont, false} : soft;
        }
        if (group >= 0) {
            if (next_text == ")" || next_text == "]" || (next_text == ">" && kind == Kind::GenericArgs))
                return {Break::Soft, group, group + 1, false};
            return {Break::Soft, group + 1, group + 1, false};
        }
        if (next == kNone) return soft;
        if (child_kind(current) == Kind::Annotation) return {Break::Soft, base, base, false};
        if (text == "pub") return {Break::Space, base, base, false};
        const Kind next_kind = child_kind(next);
        if (kind == Kind::FnItem || kind == Kind::BehaviorItem || kind == Kind::FlowItem || kind == Kind::SystemItem) {
            if (is_clause(next_kind)) {
                if (is_clause(child_kind(current))) return {Break::Soft, base + 1, base + 1, false};
                return {Break::Line, base + 1, base + 1, false};
            }
            if (next_kind == Kind::Block) {
                if (is_clause(child_kind(current))) return {Break::Line, base, base + 1, false};
                return {Break::Space, base, base + 1, false};
            }
        }
        const bool opens_body = next_kind == Kind::Block || next_kind == Kind::ArmList || next_kind == Kind::MemberList;
        if (opens_body || next_kind == Kind::ElseClause || text == "else") return {Break::Space, base, base + 1, false};
        return soft;
    }

    void indent(int levels) {
        for (int i = 0; i < levels * kIndentWidth; ++i) out_.put(' ');
        line_indent_ = levels;
    }

    void comment(const Token& t) {
        std::string_view text = tree_.token_text(t);
        while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) text.remove_suffix(1);
        if (emitted_ && newlines_ == 0) {
            out_.put(' ');
        } else if (emitted_) {
            out_.put('\n');
            if (newlines_ > 1 && !after_opener_) out_.put('\n');
            indent(gap_.comment_indent);
        }
        out_.put(text);
        newlines_ = 0;
        must_break_ = emitted_ = true;
        after_opener_ = false;
    }

    bool wants_space(std::string_view text, Kind parent) const {
        if (text == ")" || text == "]" || text == "," || text == ":" || text == "?") return false;
        if (last_ == "(" || last_ == "[" || last_ == "@") return false;
        if (text == "." || text == "::" || text == ".." || last_ == "." || last_ == "::" || last_ == "..") return false;
        if (text == "(")
            return !(parent == Kind::ArgList || parent == Kind::ParamList || parent == Kind::Pattern ||
                     parent == Kind::EffectClause || parent == Kind::VariantDecl || parent == Kind::Annotation);
        if (text == "[") return parent != Kind::IndexExpr;
        if (parent == Kind::GenericArgs && (text == "<" || text == ">")) return false;
        if (last_parent_ == Kind::GenericArgs && last_ == "<") return false;
        if (last_parent_ == Kind::UnaryExpr) return false;
        return !(last_ == "{" && text == "}");
    }

    void token(const Token& t, Kind parent) {
        const std::string_view text = tree_.token_text(t);
        if (emitted_) {
            if (must_break_ || gap_.mode == Break::Line || (gap_.mode == Break::Soft && newlines_ > 0)) {
                out_.put('\n');
                if (newlines_ > 1 && gap_.blank_ok && !after_opener_) out_.put('\n');
                indent(gap_.indent);
            } else if (gap_.mode == Break::Space || (gap_.mode == Break::Soft && wants_space(text, parent))) {
                out_.put(' ');
            }
        }
        out_.put(text);
        newlines_ = 0;
        must_break_ = false;
        emitted_ = true;
        after_opener_ = text == "{" || text == "(" || text == "[";
        last_ = text;
        last_parent_ = parent;
    }

    const Tree& tree_;
    TextOut out_;
    Gap gap_{Break::Line, 0, 0, true};
    int newlines_ = 0;
    int line_indent_ = 0;
    bool emitted_ = false;
    bool must_break_ = false;
    bool after_opener_ = false;
    std::string_view last_;
    Kind last_parent_ = Kind::SourceFile;
};

}  // namespace

Expected<Text> format_range(const Tree& tree, std::uint32_t node, std::uint32_t from, std::uint32_t to) {
    Text out(tree.text.allocator());
    Formatter formatter(tree, out);
    formatter.range(node, from, to, 0, 1);
    if (formatter.failed()) return kOutOfMemory;
    return out;
}

Expected<Text> format(const Tree& tree) {
    if (tree.has_errors()) return Error{ErrorCode::Syntax, "the source has syntax errors"};
    Text out(tree.text.allocator());
    Formatter formatter(tree, out);
    formatter.range(tree.root, 0, tree.nodes[tree.root].child_count, 0, 1);
    if (formatter.failed() || (formatter.wrote_anything() && !out.push('\n'))) return kOutOfMemory;
    return out;
}

}  // namespace stone
