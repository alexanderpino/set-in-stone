// Card edits: changes to the tree, then the formatter writes it (D6). No source text is patched.
#include "cards_common.hpp"
#include "parser.hpp"
#include "stone/json.hpp"

namespace stone {
namespace {

using cards::kNone;
using cards::View;

constexpr std::size_t kMaxEdits = 1000;

constexpr Error kBadId{ErrorCode::BadEdit, "no element or list has this id"};
constexpr Error kBadRequest{ErrorCode::BadEdit, "an edit needs op, id or list, and their arguments"};
constexpr Error kBadFragment{ErrorCode::BadEdit, "the new text is not valid in this place"};
constexpr Error kNoField{ErrorCode::BadEdit, "the element has no such field"};
constexpr Error kRestructures{ErrorCode::BadEdit, "the edit would change the structure around it"};

struct Located {
    std::uint32_t list;     // list node
    std::uint32_t ordinal;  // element number in it
    std::uint32_t element;  // element node
};

class Editor {
public:
    explicit Editor(Tree& tree) : tree_(tree), inverses_(tree.text.allocator()) {}

    Expected<EditResult> run(json::Ref edits) {
        if (edits.type() != json::Type::Array) return Error{ErrorCode::BadEdit, "expected {\"edits\":[...]}"};
        if (edits.size() > kMaxEdits) return Error{ErrorCode::BadEdit, "too many edits"};
        for (json::Ref edit = edits.first(); edit; edit = edit.next()) {
            const std::string_view op = edit.get("op").str();
            const Error* failed = nullptr;
            if (op == "delete") failed = remove(edit);
            else if (op == "insert") failed = insert(edit);
            else if (op == "set") failed = set(edit);
            else failed = fail(kBadRequest);
            if (oom_) return kOutOfMemory;
            if (failed != nullptr) return *failed;
        }
        return finish();
    }

private:
    View view_of() const { return View{tree_}; }
    const Error* fail(const Error& error) {
        error_ = error;
        return &error_;
    }
    const Error* check() { return oom_ ? fail(kOutOfMemory) : nullptr; }

    // ---- ids ----

    // Splits "r/1/0/2" and walks it: element, list, element, ... Returns the list or element node.
    bool resolve(std::string_view id, bool want_list, Located& out, std::uint32_t& list) {
        const View v = view_of();
        if (id.empty() || id[0] != 'r') return false;
        std::size_t at = 1;
        list = tree_.root;
        bool have_element = false;
        while (at < id.size()) {
            if (id[at++] != '/') return false;
            std::uint32_t n = 0;
            const auto parsed = std::from_chars(id.data() + at, id.data() + id.size(), n);
            if (parsed.ec != std::errc()) return false;
            at = static_cast<std::size_t>(parsed.ptr - id.data());
            Vec<std::uint32_t> found(tree_.text.allocator());
            if (!have_element) {
                if (!v.elements(list, found)) return oom_ = true, false;
                if (n >= found.size()) return false;
                out = {list, n, View::node_of(v.child(list, found[n]))};
            } else {
                if (!v.sublists(out.element, found)) return oom_ = true, false;
                if (n >= found.size()) return false;
                list = found[n];
            }
            have_element = !have_element;
        }
        return want_list ? !have_element : have_element;
    }

    // The node whose child is `target`.
    std::uint32_t parent_of(std::uint32_t node, std::uint32_t target) const {
        for (std::uint32_t c : tree_.children_of(node)) {
            if (!(c & kNodeBit)) continue;
            if (View::node_of(c) == target) return node;
            const std::uint32_t found = parent_of(View::node_of(c), target);
            if (found != kNone) return found;
        }
        return kNone;
    }

    Fragment fragment_for(std::uint32_t list) const {
        const View v = view_of();
        if (v.kind(list) == Kind::SourceFile) return Fragment::Items;
        if (v.kind(list) == Kind::Block) return Fragment::Statements;
        const std::uint32_t owner = parent_of(tree_.root, list);
        return owner != kNone && v.kind(owner) == Kind::MatchExpr ? Fragment::MatchArms : Fragment::RaceArms;
    }

    // ---- tree surgery ----

    // A synthetic token: its text is appended to the buffer.
    bool make_token(Kind kind, std::string_view text, std::uint32_t& index) {
        const auto offset = static_cast<std::uint32_t>(tree_.text.size());
        if (!tree_.text.append(text.data(), text.size())) return !(oom_ = true);
        index = static_cast<std::uint32_t>(tree_.tokens.size());
        if (!tree_.tokens.push({offset, static_cast<std::uint32_t>(text.size()), kind})) return !(oom_ = true);
        return true;
    }
    bool make_node(Kind kind, const Vec<std::uint32_t>& children, std::uint32_t& node) {
        node = static_cast<std::uint32_t>(tree_.nodes.size());
        const Node made{kind, static_cast<std::uint32_t>(tree_.children.size()), static_cast<std::uint32_t>(children.size())};
        if (!tree_.children.append(children.data(), children.size()) || !tree_.nodes.push(made)) return !(oom_ = true);
        return true;
    }
    void add(Vec<std::uint32_t>& out, std::uint32_t child) {
        if (!out.push(child)) oom_ = true;
    }
    // Appends children [from, to) of a node; indexes into tree_.children because it may grow.
    void copy(Vec<std::uint32_t>& out, std::uint32_t node, std::uint32_t from, std::uint32_t to) {
        for (std::uint32_t i = from; i < to; ++i) add(out, tree_.children_of(node)[i]);
    }
    void repoint(std::uint32_t node, const Vec<std::uint32_t>& children) {
        const auto first = static_cast<std::uint32_t>(tree_.children.size());
        if (!tree_.children.append(children.data(), children.size())) {
            oom_ = true;
            return;
        }
        tree_.nodes[node].first_child = first;
        tree_.nodes[node].child_count = static_cast<std::uint32_t>(children.size());
    }
    void newlines(Vec<std::uint32_t>& out, bool blank) {
        std::uint32_t token = 0;
        if (make_token(Kind::Newline, "\n", token)) {
            add(out, token);
            if (blank) add(out, token);
        }
    }
    bool is_space(std::uint32_t c) const {
        return !(c & kNodeBit) && (tree_.tokens[c].kind == Kind::Whitespace || tree_.tokens[c].kind == Kind::Newline);
    }
    // Replaces the blank space at `at` by one newline, or two for a blank line.
    void set_blank(std::uint32_t list, std::uint32_t at, bool blank) {
        const View v = view_of();
        std::uint32_t after = at;
        while (after < v.count(list) && is_space(v.child(list, after))) ++after;
        const std::uint32_t count = v.count(list);
        Vec<std::uint32_t> children(tree_.text.allocator());
        copy(children, list, 0, at);
        newlines(children, blank);
        copy(children, list, after, count);
        if (!oom_) repoint(list, children);
    }

    bool record(json::Writer& writer) {
        auto text = writer.take();
        if (!text) return !(oom_ = true);
        if (!ends_.push(static_cast<std::uint32_t>(inverses_.size())) ||
            !inverses_.append(text->data(), text->size()))
            return !(oom_ = true);
        return true;
    }

    // ---- operations ----

    const Error* remove(json::Ref edit) {
        Located at{};
        std::uint32_t list = 0;
        if (!resolve(edit.get("id").str(), false, at, list)) return fail(kBadId);
        const View v = view_of();
        Vec<std::uint32_t> positions(tree_.text.allocator());
        if (!v.elements(at.list, positions)) return fail(kOutOfMemory);
        const std::uint32_t begin = anchor(at.list, positions, at.ordinal);
        const std::uint32_t end = v.trailing_end(at.list, positions[at.ordinal] + 1);
        auto unit = format_range(tree_, at.list, begin, end);
        if (!unit) return fail(kOutOfMemory);

        const std::string_view id = edit.get("id").str();
        json::Writer inverse(tree_.text.allocator());
        inverse.begin_object();
        inverse.key("op"), inverse.string("insert");
        inverse.key("list"), inverse.string(id.substr(0, id.rfind('/')));
        inverse.key("index"), inverse.number(at.ordinal);
        inverse.key("source"), inverse.string(stone::view(*unit));
        inverse.key("blank_before"), inverse.boolean(v.blank_at(at.list, begin));
        inverse.key("next_blank_before"), inverse.boolean(v.blank_at(at.list, end));
        inverse.end_object();
        if (!record(inverse)) return check();

        const std::uint32_t count = v.count(at.list);
        Vec<std::uint32_t> children(tree_.text.allocator());
        copy(children, at.list, 0, begin);
        copy(children, at.list, end, count);
        if (!oom_) repoint(at.list, children);
        if (const json::Ref blank = edit.get("next_blank_before"); blank && !oom_) set_blank(at.list, begin, blank.boolean());
        return check();
    }

    // Where element `ordinal` begins: after the previous one and its trailing comment.
    std::uint32_t anchor(std::uint32_t list, const Vec<std::uint32_t>& positions, std::uint32_t ordinal) const {
        const View v = view_of();
        if (ordinal > 0) return v.trailing_end(list, positions[ordinal - 1] + 1);
        return v.kind(list) == Kind::SourceFile ? 0 : v.trailing_end(list, 1);
    }

    // Parses `source` into nodes and trivia for a list of this kind. kNone when it does not parse.
    std::uint32_t fragment(std::string_view source, Fragment kind) {
        const std::size_t errors = tree_.diagnostics.size();
        auto node = parse_fragment(tree_, source, kind);
        if (!node) {
            if (node.error().code == ErrorCode::OutOfMemory) oom_ = true;
            return kNone;
        }
        return tree_.diagnostics.size() == errors ? *node : kNone;
    }

    const Error* insert(json::Ref edit) {
        Located owner{};
        std::uint32_t list = 0;
        const std::string_view id = edit.get("list").str();
        if (!resolve(id, true, owner, list)) return fail(kBadId);
        const json::Ref index = edit.get("index");
        const json::Ref source = edit.get("source");
        if (index.type() != json::Type::Number || source.type() != json::Type::String) return fail(kBadRequest);

        const std::uint32_t made = fragment(source.str(), fragment_for(list));
        if (made == kNone) return oom_ ? check() : fail(kBadFragment);
        const View v = view_of();
        Vec<std::uint32_t> inserted(tree_.text.allocator()), positions(tree_.text.allocator());
        if (!v.elements(made, inserted) || !v.elements(list, positions)) return fail(kOutOfMemory);
        if (inserted.size() != 1) return fail(kBadFragment);

        const double wanted = index.number();
        const auto count = static_cast<std::uint32_t>(positions.size());
        if (!(wanted >= -1 && wanted <= count)) return fail(kBadId);
        const std::uint32_t ordinal = wanted == -1 ? count : static_cast<std::uint32_t>(wanted);
        if (ordinal != wanted && wanted != -1) return fail(kBadId);

        const std::uint32_t at = anchor(list, positions, ordinal);
        const bool rest_blank = v.blank_at(list, at);
        const std::uint32_t length = v.count(list);
        const std::uint32_t made_length = v.count(made);
        std::uint32_t first = 0, last = made_length;
        while (first < last && is_space(v.child(made, first))) ++first;
        while (last > first && is_space(v.child(made, last - 1))) --last;

        Vec<std::uint32_t> children(tree_.text.allocator());
        copy(children, list, 0, at);
        newlines(children, edit.get("blank_before").boolean());
        copy(children, made, first, last);
        const auto rest = static_cast<std::uint32_t>(children.size());
        copy(children, list, at, length);
        if (oom_) return check();
        repoint(list, children);
        const json::Ref blank = edit.get("next_blank_before");
        set_blank(list, rest, blank ? blank.boolean() : rest_blank);

        Text element(tree_.text.allocator());
        TextOut out{element};
        out.put(id), out.put('/'), out.number(ordinal);
        if (out.failed) return fail(kOutOfMemory);
        json::Writer inverse(tree_.text.allocator());
        inverse.begin_object();
        inverse.key("op"), inverse.string("delete");
        inverse.key("id"), inverse.string(stone::view(element));
        inverse.key("next_blank_before"), inverse.boolean(rest_blank);
        inverse.end_object();
        record(inverse);
        return check();
    }

    // The inverse of any `set` is the element's previous source.
    bool record_source(std::string_view id, std::uint32_t element) {
        auto before = format_range(tree_, element, 0, view_of().count(element));
        if (!before) return !(oom_ = true);
        json::Writer inverse(tree_.text.allocator());
        inverse.begin_object();
        inverse.key("op"), inverse.string("set");
        inverse.key("id"), inverse.string(id);
        inverse.key("field"), inverse.string("source");
        inverse.key("value"), inverse.string(stone::view(*before));
        inverse.end_object();
        return record(inverse);
    }

    const Error* set(json::Ref edit) {
        Located at{};
        std::uint32_t list = 0;
        const std::string_view id = edit.get("id").str();
        const std::string_view field = edit.get("field").str();
        const json::Ref value = edit.get("value");
        if (!resolve(id, false, at, list)) return fail(kBadId);
        if (!value || (value.type() != json::Type::String && value.type() != json::Type::Null)) return fail(kBadRequest);
        if (!record_source(id, at.element)) return check();
        if (field == "title" || field == "note") return set_card(at.element, field == "title", value);
        if (field == "source") return set_element(at, value);
        return set_slot(at.element, field, value);
    }

    const Error* set_element(const Located& at, json::Ref value) {
        if (value.type() != json::Type::String) return fail(kBadRequest);
        const std::uint32_t made = fragment(value.str(), fragment_for(at.list));
        if (made == kNone) return oom_ ? check() : fail(kBadFragment);
        const View v = view_of();
        Vec<std::uint32_t> inserted(tree_.text.allocator()), positions(tree_.text.allocator());
        if (!v.elements(made, inserted) || !v.elements(at.list, positions)) return fail(kOutOfMemory);
        if (inserted.size() != 1) return fail(kBadFragment);
        for (std::uint32_t c : tree_.children_of(made))
            if (!(c & kNodeBit) && tree_.tokens[c].kind == Kind::Comment) return fail(kBadFragment);
        const std::uint32_t replacement = v.child(made, inserted[0]);
        const std::uint32_t position = positions[at.ordinal], length = v.count(at.list);
        Vec<std::uint32_t> children(tree_.text.allocator());
        copy(children, at.list, 0, position);
        add(children, replacement);
        copy(children, at.list, position + 1, length);
        if (!oom_) repoint(at.list, children);
        return check();
    }

    // A fragment that must be one expression, pattern or type, with no comments of its own.
    std::uint32_t single(std::string_view source, Fragment kind) {
        const std::size_t tokens = tree_.tokens.size();
        const std::uint32_t made = fragment(source, kind);
        if (made == kNone) return kNone;
        for (std::size_t i = tokens; i < tree_.tokens.size(); ++i)
            if (tree_.tokens[i].kind == Kind::Comment) return kNone;
        const View v = view_of();
        const std::uint32_t position = v.last_node_position(made);
        return position == kNone ? kNone : v.child(made, position);
    }

    const Error* set_slot(std::uint32_t element, std::string_view field, json::Ref value) {
        cards::Slots slots(tree_.text.allocator());
        cards::slots_of(view_of(), element, slots);
        if (slots.failed) return fail(kOutOfMemory);
        const cards::Slot* found = slots.find(field);
        if (found == nullptr) return fail(kNoField);
        const cards::Slot slot = *found;
        const bool optional = field == "every";

        if (value.type() == json::Type::Null) {
            if (!optional) return fail(kNoField);
            if (slot.to > slot.from) drop_every(element);
            return check();
        }

        std::uint32_t replacement = 0;
        if (field == "bind" || field == "name" || field == "label") {
            // a single identifier token
            const std::uint32_t made = single(value.str(), Fragment::Expression);
            if (made == kNone || !(made & kNodeBit)) return oom_ ? check() : fail(kBadFragment);
            const View v = view_of();
            const std::uint32_t node = View::node_of(made);
            if (v.kind(node) != Kind::NameExpr || v.count(node) != 1) return fail(kBadFragment);
            replacement = v.child(node, 0);
        } else {
            const Fragment kind = field == "pattern" ? Fragment::Pattern : field == "type" ? Fragment::Type : Fragment::Expression;
            replacement = single(value.str(), kind);
            if (replacement == kNone) return oom_ ? check() : fail(kBadFragment);
        }

        const std::uint32_t length = view_of().count(slot.node);
        Vec<std::uint32_t> children(tree_.text.allocator());
        copy(children, slot.node, 0, slot.from);
        if (optional && slot.to == slot.from) {
            std::uint32_t word = 0, clause = 0;
            Vec<std::uint32_t> parts(tree_.text.allocator());
            if (!make_token(Kind::Ident, "every", word)) return check();
            add(parts, word), add(parts, replacement);
            if (!make_node(Kind::EveryClause, parts, clause)) return check();
            add(children, clause | kNodeBit);
        } else {
            add(children, replacement);
        }
        copy(children, slot.node, slot.to, length);
        if (!oom_) repoint(slot.node, children);
        return check();
    }

    void drop_every(std::uint32_t element) {
        const View v = view_of();
        const std::uint32_t wait = cards::wait_of(v, cards::head_of(v, element));
        if (wait == kNone) return;
        const std::uint32_t at = v.position_of_kind(wait, Kind::EveryClause), length = v.count(wait);
        if (at == kNone) return;
        Vec<std::uint32_t> children(tree_.text.allocator());
        copy(children, wait, 0, at);
        copy(children, wait, at + 1, length);
        if (!oom_) repoint(wait, children);
    }

    static void quote(TextOut& out, std::string_view text) {
        out.put('"');
        for (char c : text) {
            if (c == '"' || c == '\\') out.put('\\'), out.put(c);
            else if (c == '\n') out.put("\\n");
            else if (c == '\t') out.put("\\t");
            else out.put(c);
        }
        out.put('"');
    }

    // Rebuilds `@card(...)` with a new title or note.
    const Error* set_card(std::uint32_t element, bool title, json::Ref value) {
        const View v = view_of();
        const std::uint32_t old = v.annotation(element, "card");
        // the current arguments as source, so the other one survives unchanged
        Text kept(tree_.text.allocator());
        if (old != kNone) {
            std::string_view label;
            for (std::uint32_t i = v.position_of_text(old, "("); i < v.count(old); ++i) {
                const std::uint32_t c = v.child(old, i);
                if (!v.is_node(c)) {
                    if (tree_.tokens[c].kind == Kind::Ident) label = v.text(c);
                    if (v.text(c) == ",") label = {};
                    continue;
                }
                if (label != (title ? "note" : "")) continue;
                auto text = format_range(tree_, View::node_of(c), 0, v.count(View::node_of(c)));
                if (!text || !kept.append(text->data(), text->size())) return fail(kOutOfMemory);
            }
        }
        Text annotation(tree_.text.allocator());
        TextOut out{annotation};
        const bool has_new = value.type() == json::Type::String;
        const bool has_title = title ? has_new : !kept.empty();
        const bool has_note = title ? !kept.empty() : has_new;
        if (has_note && !has_title) return fail(Error{ErrorCode::BadEdit, "a card with a note needs a title"});
        if (has_title || has_note) {
            out.put("@card(");
            if (has_title) title ? quote(out, value.str()) : out.put(stone::view(kept));
            if (has_title && has_note) out.put(", ");
            if (has_note) {
                out.put("note: ");
                title ? out.put(stone::view(kept)) : quote(out, value.str());
            }
            out.put(")\n");
        }
        if (out.failed) return fail(kOutOfMemory);

        std::uint32_t made = kNone;
        if (!annotation.empty()) {
            made = fragment(stone::view(annotation), Fragment::Annotation);
            if (made == kNone) return oom_ ? check() : fail(kBadFragment);
        }
        const View now = view_of();
        const std::uint32_t length = now.count(element);
        std::uint32_t position = kNone;
        for (std::uint32_t i = 0; i < length; ++i)
            if (now.child(element, i) == (old | kNodeBit) && old != kNone) position = i;

        Vec<std::uint32_t> children(tree_.text.allocator());
        if (position != kNone && made != kNone) {
            copy(children, element, 0, position);
            add(children, now.child(made, 0));
            copy(children, element, position + 1, length);
        } else if (position != kNone) {
            std::uint32_t after = position + 1;
            while (after < length && is_space(now.child(element, after))) ++after;
            copy(children, element, 0, position);
            copy(children, element, after, length);
        } else if (made != kNone) {
            copy(children, made, 0, now.count(made));
            copy(children, element, 0, length);
        } else {
            return nullptr;
        }
        if (!oom_) repoint(element, children);
        return check();
    }

    // Comments in the tree, to see that none was lost or smuggled in.
    std::size_t comment_count(const Tree& tree, std::uint32_t node) const {
        std::size_t count = 0;
        for (std::uint32_t c : tree.children_of(node)) {
            if (c & kNodeBit) count += comment_count(tree, View::node_of(c));
            else if (tree.tokens[c].kind == Kind::Comment) ++count;
        }
        return count;
    }

    Expected<EditResult> finish() {
        auto text = format(tree_);
        if (!text) return text.error();
        auto again = parse(stone::view(*text), tree_.text.allocator());
        if (!again) return again.error();
        if (again->has_errors() || !same_shape(tree_, *again) ||
            comment_count(tree_, tree_.root) != comment_count(*again, again->root))
            return kRestructures;
        json::Writer inverse(tree_.text.allocator());
        inverse.begin_object();
        inverse.key("edits"), inverse.begin_array();
        for (std::size_t i = ends_.size(); i > 0; --i) {
            const std::size_t from = ends_[i - 1];
            const std::size_t to = i == ends_.size() ? inverses_.size() : ends_[i];
            inverse.raw({inverses_.data() + from, to - from});
        }
        inverse.end_array();
        inverse.end_object();
        auto done = inverse.take();
        if (!done) return done.error();
        return EditResult{std::move(*text), std::move(*done)};
    }

    Tree& tree_;
    Text inverses_;                 // inverse edits, one after another
    Vec<std::uint32_t> ends_{tree_.text.allocator()};  // where each starts
    Error error_{ErrorCode::BadEdit, ""};
    bool oom_ = false;
};

}  // namespace

Expected<EditResult> apply_edits(Tree tree, std::string_view edits_json) {
    if (tree.has_errors()) return Error{ErrorCode::Syntax, "the source has syntax errors"};
    auto request = json::parse(edits_json, tree.text.allocator());
    if (!request) return request.error();
    Editor editor(tree);
    return editor.run(request->root().get("edits"));
}

}  // namespace stone
