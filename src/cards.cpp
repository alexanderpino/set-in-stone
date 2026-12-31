// `stonec cards`: the B8 card view of a script as JSON (D6).
#include "cards_common.hpp"
#include "stone/json.hpp"

namespace stone {
namespace {

using cards::kNone;
using cards::View;

constexpr int kMaxCallsFollowed = 16;

// Writes one document. Failures are sticky and checked once at the end.
class CardWriter {
public:
    CardWriter(const Tree& tree) : v_{tree}, out_(tree.text.allocator()), id_(tree.text.allocator()) {}

    Expected<Text> run(std::string_view file_name) {
        const std::uint32_t root = v_.tree.root;
        set_id("r");
        out_.begin_object();
        out_.key("version"), out_.number(1);
        out_.key("file"), out_.string(file_name);
        out_.key("params"), out_.begin_array();
        each_item(root, true);
        out_.end_array();
        out_.key("items"), out_.begin_array();
        each_item(root, false);
        out_.end_array();
        out_.end_object();
        if (failed_) return kOutOfMemory;
        return out_.take();
    }

private:
    // ---- ids and text ----

    void set_id(std::string_view id) {
        id_.clear();
        append_id(id);
    }
    void append_id(std::string_view bytes) {
        if (!id_.append(bytes.data(), bytes.size())) failed_ = true;
    }
    // Extends the id by `/n` and returns the length to truncate back to.
    std::size_t enter(std::size_t n) {
        const std::size_t before = id_.size();
        TextOut out{id_};
        out.put('/'), out.number(n);
        if (out.failed) failed_ = true;
        return before;
    }
    void leave(std::size_t length) { id_.truncate(length); }
    void write_id(const char* key = "id") { out_.key(key), out_.string(view(id_)); }

    void source(std::uint32_t node, std::uint32_t from, std::uint32_t to) {
        auto text = format_range(v_.tree, node, from, to);
        if (!text) {
            failed_ = true;
            return out_.string("");
        }
        out_.string(view(*text));
    }
    void source(std::uint32_t node) { source(node, 0, v_.count(node)); }
    void slot_source(const cards::Slot& slot) {
        const std::uint32_t c = slot.to > slot.from ? v_.child(slot.node, slot.from) : 0;
        if (slot.to == slot.from) return out_.null();
        if (v_.is_node(c)) return source(View::node_of(c));
        out_.string(v_.text(c));
    }

    // ---- annotations and comments ----

    // The string of `@card`'s title (no label) or `note:`, unescaped.
    void card_text(std::uint32_t element, const char* key) {
        out_.key(key);
        const std::uint32_t card = v_.annotation(element, "card");
        if (card == kNone) return out_.null();
        const std::string_view wanted = key == std::string_view("note") ? "note" : "";
        std::string_view label;
        for (std::uint32_t i = v_.position_of_text(card, "("); i < v_.count(card); ++i) {
            const std::uint32_t c = v_.child(card, i);
            if (!v_.is_node(c)) {
                if (v_.tree.tokens[c].kind == Kind::Ident) label = v_.text(c);
                if (v_.text(c) == ",") label = {};
                continue;
            }
            if (label != wanted) continue;
            const std::uint32_t literal = View::node_of(c);
            const std::string_view raw = v_.count(literal) > 0 ? v_.text(v_.child(literal, 0)) : std::string_view();
            if (raw.size() < 2 || raw.front() != '"') continue;
            Text plain(v_.tree.text.allocator());
            TextOut text{plain};
            for (std::size_t k = 1; k + 1 < raw.size(); ++k) {
                char ch = raw[k];
                if (ch == '\\' && k + 2 < raw.size()) {
                    ch = raw[++k];
                    if (ch == 'n') ch = '\n';
                    else if (ch == 't') ch = '\t';
                }
                text.put(ch);
            }
            if (text.failed) failed_ = true;
            return out_.string(view(plain));
        }
        out_.null();
    }
    void comments(std::uint32_t list, std::uint32_t from, std::uint32_t to) {
        out_.key("comments"), out_.begin_array();
        for (std::uint32_t i = from; i < to; ++i) {
            const std::uint32_t c = v_.child(list, i);
            if (v_.is_node(c) || v_.tree.tokens[c].kind != Kind::Comment) continue;
            std::string_view text = v_.text(c);
            while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) text.remove_suffix(1);
            out_.string(text);
        }
        out_.end_array();
    }
    // The leading and trailing comments of the element at `position` in `list`.
    void unit_comments(std::uint32_t list, std::uint32_t previous, std::uint32_t position) {
        const std::uint32_t from = previous == kNone ? (v_.kind(list) == Kind::SourceFile ? 0 : v_.trailing_end(list, 1))
                                                     : v_.trailing_end(list, previous + 1);
        comments(list, from, v_.trailing_end(list, position + 1));
    }

    // ---- items ----

    static std::string_view item_kind(Kind k) {
        switch (k) {
            case Kind::UseItem: return "use";
            case Kind::StructItem: return "struct";
            case Kind::EnumItem: return "enum";
            case Kind::StateItem: return "state";
            case Kind::FnItem: return "fn";
            case Kind::BehaviorItem: return "behavior";
            case Kind::FlowItem: return "flow";
            case Kind::SystemItem: return "system";
            default: return "param";
        }
    }

    void each_item(std::uint32_t root, bool params) {
        Vec<std::uint32_t> positions(v_.tree.text.allocator());
        if (!v_.elements(root, positions)) failed_ = true;
        for (std::size_t i = 0; i < positions.size(); ++i) {
            const std::uint32_t item = View::node_of(v_.child(root, positions[i]));
            if ((v_.kind(item) == Kind::LetItem) != params) continue;
            const std::size_t mark = enter(i);
            out_.begin_object();
            write_id();
            if (params) param(item);
            else routine(item);
            card_text(item, "title");
            card_text(item, "note");
            unit_comments(root, i == 0 ? kNone : positions[i - 1], positions[i]);
            out_.end_object();
            leave(mark);
        }
    }

    void param(std::uint32_t item) {
        cards::Slots slots(v_.tree.text.allocator());
        cards::slots_of(v_, item, slots);
        if (slots.failed) failed_ = true;
        out_.key("name"), out_.string(v_.name_of(item));
        for (const char* key : {"type", "value"}) {
            out_.key(key);
            if (const cards::Slot* slot = slots.find(key)) slot_source(*slot);
            else out_.null();
        }
        const cards::Slot* low = slots.find("min");
        const cards::Slot* high = slots.find("max");
        out_.key("range");
        if (low == nullptr || high == nullptr) return out_.null();
        out_.begin_array();
        slot_source(*low), slot_source(*high);
        out_.end_array();
    }

    void routine(std::uint32_t item) {
        const Kind k = v_.kind(item);
        const bool has_cards = k == Kind::BehaviorItem || k == Kind::FlowItem;
        out_.key("kind"), out_.string(item_kind(k));
        out_.key("name"), out_.string(v_.name_of(item));
        out_.key("closed"), out_.boolean(!has_cards);
        if (k != Kind::BehaviorItem && k != Kind::FlowItem && k != Kind::FnItem && k != Kind::SystemItem) {
            out_.key("source");
            return source(item);
        }
        out_.key("params"), out_.begin_array();
        if (const std::uint32_t list = v_.find(item, Kind::ParamList); list != kNone)
            for (std::uint32_t c : v_.tree.children_of(list))
                if (v_.is_node(c)) source(View::node_of(c));
        out_.end_array();
        out_.key("effects"), out_.begin_object();
        for (const char* effect : {"reads", "writes", "emits"}) {
            out_.key(effect), out_.begin_array();
            for (std::uint32_t c : v_.tree.children_of(item)) {
                if (!v_.is_node(c) || v_.child_kind(c) != Kind::EffectClause) continue;
                const std::uint32_t clause = View::node_of(c);
                if (v_.position_of_text(clause, effect) == kNone) continue;
                for (std::uint32_t path : v_.tree.children_of(clause))
                    if (v_.is_node(path)) source(View::node_of(path));
            }
            out_.end_array();
        }
        out_.end_object();
        if (!has_cards) return;
        item_ = item;
        const std::uint32_t body = v_.find(item, Kind::Block);
        if (body == kNone) return;
        const std::size_t mark = enter(0);
        out_.key("body"), out_.begin_object();
        write_id("list");
        out_.key("cards");
        card_list(body);
        out_.end_object();
        leave(mark);
    }

    // ---- cards ----

    // Whether a subtree may be folded into a STEP card.
    bool small(std::uint32_t node) const {
        switch (v_.kind(node)) {
            case Kind::WaitExpr: case Kind::ReturnStmt: case Kind::BreakStmt: case Kind::ContinueStmt:
            case Kind::HoldStmt: case Kind::CheckpointStmt: case Kind::RaceExpr: case Kind::SyncExpr:
            case Kind::MatchExpr: case Kind::LoopStmt: case Kind::WhileStmt: return false;
            default: break;
        }
        std::uint32_t statements = 0;
        for (std::uint32_t c : v_.tree.children_of(node)) {
            if (!v_.is_node(c)) continue;
            ++statements;
            if (!small(View::node_of(c))) return false;
        }
        return v_.kind(node) != Kind::Block || statements <= cards::kStepInlineStatementLimit;
    }
    bool has_wait(std::uint32_t node) const {
        if (v_.kind(node) == Kind::WaitExpr) return true;
        for (std::uint32_t c : v_.tree.children_of(node))
            if (v_.is_node(c) && has_wait(View::node_of(c))) return true;
        return false;
    }

    std::string_view card_type(std::uint32_t element) const {
        switch (v_.kind(element)) {
            case Kind::ReturnStmt: return "return";
            case Kind::BreakStmt: return "break";
            case Kind::ContinueStmt: return "continue";
            case Kind::HoldStmt: return "hold";
            case Kind::CheckpointStmt: return "checkpoint";
            case Kind::ForStmt: return small(element) ? "step" : "for";
            case Kind::WhileStmt: return "while";
            default: break;
        }
        if (cards::is_arm(v_.kind(element))) {
            const std::uint32_t at = v_.last_node_position(element);
            if (at != kNone) {
                const Kind body = v_.child_kind(v_.child(element, at));
                if (body == Kind::ReturnStmt || body == Kind::BreakStmt || body == Kind::ContinueStmt ||
                    body == Kind::AssignStmt)
                    return card_type(View::node_of(v_.child(element, at)));
            }
        }
        const std::uint32_t head = cards::head_of(v_, element);
        if (head == kNone) return "step";
        switch (v_.kind(head)) {
            case Kind::IfExpr: return small(head) ? "step" : "if";
            case Kind::IfLetExpr: return small(head) ? "step" : "if_let";
            case Kind::MatchExpr: return "match";
            case Kind::RaceExpr: return "race";
            case Kind::SyncExpr: return "sync";
            case Kind::LoopStmt: return "loop";
            default: return has_wait(head) ? "wait" : "step";
        }
    }

    void card_list(std::uint32_t list) {
        Vec<std::uint32_t> positions(v_.tree.text.allocator());
        if (!v_.elements(list, positions)) failed_ = true;
        const auto element = [&](std::size_t i) { return View::node_of(v_.child(list, positions[i])); };
        out_.begin_array();
        for (std::size_t i = 0; i < positions.size() && !failed_;) {
            if (card_type(element(i)) != "step") {
                const std::size_t mark = enter(i);
                card(element(i), list, i == 0 ? kNone : positions[i - 1], positions[i]);
                leave(mark);
                ++i;
                continue;
            }
            out_.begin_object();
            const std::size_t first = enter(i);
            write_id();
            leave(first);
            out_.key("card"), out_.string("step");
            card_text(element(i), "title");
            card_text(element(i), "note");
            out_.key("statements"), out_.begin_array();
            // an annotated statement heads its own card
            for (const std::size_t head = i; i < positions.size() && card_type(element(i)) == "step" &&
                                             (i == head || v_.annotation(element(i), "card") == kNone);
                 ++i) {
                const std::size_t mark = enter(i);
                out_.begin_object();
                write_id();
                out_.key("source"), source(element(i));
                unit_comments(list, i == 0 ? kNone : positions[i - 1], positions[i]);
                out_.end_object();
                leave(mark);
            }
            out_.end_array();
            out_.end_object();
        }
        out_.end_array();
    }

    // One card object; the current id is the element's.
    void card(std::uint32_t element, std::uint32_t list, std::uint32_t previous, std::uint32_t position) {
        const std::string_view type = card_type(element);
        out_.begin_object();
        write_id();
        out_.key("card"), out_.string(type);
        card_text(element, "title");
        card_text(element, "note");
        unit_comments(list, previous, position);
        fields(element, type == "step");
        lanes(element, type == "loop");
        out_.end_object();
    }

    void fields(std::uint32_t element, bool step) {
        cards::Slots slots(v_.tree.text.allocator());
        cards::slots_of(v_, element, slots);
        if (slots.failed) failed_ = true;
        out_.key("fields"), out_.begin_object();
        for (const cards::Slot& slot : slots.list) {
            if (step || slot.to == slot.from) continue;
            out_.key(slot.name);
            slot_source(slot);
        }
        out_.end_object();
        const cards::Slot* duration = slots.find("duration");
        if (duration == nullptr) return;
        const std::uint32_t c = v_.child(duration->node, duration->from);
        if (!v_.is_node(c) || v_.child_kind(c) != Kind::NameExpr) return;
        const std::string_view name = v_.name_of(View::node_of(c));
        const std::uint32_t item = find_item(Kind::LetItem, name);
        if (item == kNone) return;
        const std::uint32_t equals = v_.position_of_text(item, "=");
        const std::uint32_t value = equals == kNone ? kNone : v_.node_position(item, equals);
        if (value == kNone) return;
        out_.key("resolved");
        source(View::node_of(v_.child(item, value)));
    }

    // ---- lanes ----

    void lane(std::uint32_t block, std::string_view label, const char* result) {
        out_.begin_object();
        write_id("list");
        out_.key("label");
        if (label.empty()) out_.null();
        else out_.string(label);
        if (result != nullptr) out_.key("result"), out_.string(result);
        out_.key("cards");
        card_list(block);
        out_.end_object();
    }

    // "ok" or "err" for a pattern of a Result.
    const char* result_of(std::uint32_t pattern) const {
        const std::uint32_t at = v_.position_of_name(pattern);
        if (at == kNone || v_.position_of_text(pattern, "(") == kNone) return nullptr;
        const std::string_view name = v_.text(v_.child(pattern, at));
        return name == "Ok" ? "ok" : name == "Err" ? "err" : nullptr;
    }

    void lanes(std::uint32_t element, bool inside_loop) {
        const bool was_looping = in_loop_;
        in_loop_ = in_loop_ || inside_loop;
        const std::uint32_t head = cards::head_of(v_, element);
        Vec<std::uint32_t> lists(v_.tree.text.allocator());
        if (!v_.sublists(element, lists)) failed_ = true;

        for (std::size_t k = 0; k < lists.size(); ++k) {
            if (v_.kind(lists[k]) != Kind::ArmList) continue;
            const std::size_t mark = enter(k);
            write_id("arms");
            leave(mark);
            break;
        }
        if (head != kNone && v_.kind(head) == Kind::MatchExpr && in_loop_) diagram(head);

        out_.key("lanes"), out_.begin_array();
        for (std::size_t k = 0; k < lists.size() && !failed_; ++k) {
            const std::size_t mark = enter(k);
            if (v_.kind(lists[k]) == Kind::ArmList) arm_lanes(lists[k]);
            else block_lane(head, lists[k]);
            leave(mark);
        }
        out_.end_array();
        in_loop_ = was_looping;
    }

    // Labels a block of an `if` chain; other blocks have no label.
    void block_lane(std::uint32_t head, std::uint32_t block) {
        if (head == kNone || (v_.kind(head) != Kind::IfExpr && v_.kind(head) != Kind::IfLetExpr))
            return lane(block, {}, nullptr);
        const char* result = nullptr;
        if (const std::uint32_t pattern = v_.find(head, Kind::Pattern); pattern != kNone) result = result_of(pattern);
        std::uint32_t branch = head;
        for (std::string_view label = "then"; branch != kNone; label = "else if") {
            if (v_.find(branch, Kind::Block) == block) return lane(block, label, result);
            const std::uint32_t other = v_.find(branch, Kind::ElseClause);
            if (other == kNone) break;
            if (v_.find(other, Kind::Block) == block) {
                const char* opposite = result == nullptr ? nullptr : result[0] == 'o' ? "err" : "ok";
                return lane(block, "else", opposite);
            }
            branch = v_.find(other, Kind::IfExpr) != kNone ? v_.find(other, Kind::IfExpr) : v_.find(other, Kind::IfLetExpr);
        }
        lane(block, {}, nullptr);
    }

    void arm_lanes(std::uint32_t arms) {
        Vec<std::uint32_t> positions(v_.tree.text.allocator());
        if (!v_.elements(arms, positions)) failed_ = true;
        bool of_result = false;
        for (std::uint32_t position : positions) {
            const std::uint32_t arm = View::node_of(v_.child(arms, position));
            const std::uint32_t pattern = v_.find(arm, Kind::Pattern);
            if (pattern != kNone && result_of(pattern) != nullptr) of_result = true;
        }
        for (std::size_t i = 0; i < positions.size() && !failed_; ++i) {
            const std::uint32_t arm = View::node_of(v_.child(arms, positions[i]));
            const std::size_t mark = enter(i);
            const std::uint32_t body = v_.last_node_position(arm);
            const bool braces = body != kNone && v_.child_kind(v_.child(arm, body)) == Kind::Block;
            out_.begin_object();
            if (braces) {
                write_id();
                fields(arm, false);
                const std::size_t list = enter(0);
                write_id("list");
                leave(list);
            } else {
                out_.key("list"), out_.null();
            }
            out_.key("label");
            if (const std::uint32_t pattern = v_.find(arm, Kind::Pattern); pattern != kNone) {
                source(pattern);
                if (const char* result = of_result ? result_of(pattern) : nullptr) out_.key("result"), out_.string(result);
            } else {
                out_.string(v_.name_of(arm));
            }
            out_.key("cards");
            if (braces) {
                const std::size_t list = enter(0);
                card_list(View::node_of(v_.child(arm, body)));
                leave(list);
            } else {
                out_.begin_array();
                card(arm, arms, i == 0 ? kNone : positions[i - 1], positions[i]);
                out_.end_array();
            }
            out_.end_object();
            leave(mark);
        }
    }

    // ---- state diagram ----

    std::uint32_t find_item(Kind kind, std::string_view name) const {
        for (std::uint32_t c : v_.tree.children_of(v_.tree.root)) {
            if (!v_.is_node(c)) continue;
            const std::uint32_t item = View::node_of(c);
            if (v_.kind(item) == kind && v_.name_of(item) == name) return item;
        }
        return kNone;
    }

    // The name of a `Type` node without its generic arguments.
    std::string_view type_name(std::uint32_t owner) const {
        const std::uint32_t type = v_.find(owner, Kind::Type);
        return type == kNone ? std::string_view() : v_.name_of(type);
    }

    // The enum behind `param.field`, where param is a state of the current item.
    std::uint32_t enum_of(std::uint32_t subject) const {
        if (v_.kind(subject) != Kind::FieldExpr) return kNone;
        const std::uint32_t at = v_.node_position(subject);
        if (at == kNone) return kNone;
        const std::uint32_t owner = View::node_of(v_.child(subject, at));
        const std::uint32_t params = v_.find(item_, Kind::ParamList);
        if (v_.kind(owner) != Kind::NameExpr || params == kNone) return kNone;
        for (std::uint32_t c : v_.tree.children_of(params)) {
            if (!v_.is_node(c) || v_.name_of(View::node_of(c)) != v_.name_of(owner)) continue;
            const std::uint32_t state = find_item(Kind::StateItem, type_name(View::node_of(c)));
            const std::uint32_t members = state == kNone ? kNone : v_.find(state, Kind::MemberList);
            if (members == kNone) return kNone;
            for (std::uint32_t field : v_.tree.children_of(members))
                if (v_.is_node(field) && v_.name_of(View::node_of(field)) == v_.last_name(subject))
                    return find_item(Kind::EnumItem, type_name(View::node_of(field)));
        }
        return kNone;
    }

    // Targets of one match arm, as variant names; "any" when unknown.
    struct Targets {
        Vec<std::string_view> names;
        Vec<std::uint32_t> visited;  // items already followed
        std::string_view enumeration;
        explicit Targets(Allocator a) : names(a), visited(a) {}
    };

    void add_target(Targets& t, std::string_view name) {
        for (std::string_view known : t.names)
            if (known == name) return;
        if (!t.names.push(name)) failed_ = true;
    }

    // `Enum::Variant`, written as a path.
    bool variant(Targets& t, std::uint32_t path) {
        if (v_.kind(path) != Kind::PathExpr) return false;
        const std::uint32_t at = v_.position_of_name(path);
        if (at == kNone || v_.text(v_.child(path, at)) != t.enumeration) return false;
        add_target(t, v_.last_name(path));
        return true;
    }

    // Everything a local routine can return.
    bool follow(Targets& t, std::uint32_t call) {
        const std::uint32_t at = v_.node_position(call);
        if (at == kNone) return false;
        const std::uint32_t callee = View::node_of(v_.child(call, at));
        if (v_.kind(callee) != Kind::NameExpr) return false;
        std::uint32_t item = kNone;
        for (Kind k : {Kind::BehaviorItem, Kind::FlowItem, Kind::FnItem})
            if (item == kNone) item = find_item(k, v_.name_of(callee));
        if (item == kNone) return false;
        for (std::uint32_t seen : t.visited)
            if (seen == item) return true;
        if (t.visited.size() >= kMaxCallsFollowed) return false;
        if (!t.visited.push(item)) failed_ = true;
        returns(t, item);
        if (const std::uint32_t body = v_.find(item, Kind::Block); body != kNone) values(t, body);
        return true;
    }
    void returns(Targets& t, std::uint32_t node) {
        if (v_.kind(node) == Kind::ReturnStmt) {
            if (const std::uint32_t at = v_.node_position(node); at != kNone) values(t, View::node_of(v_.child(node, at)));
            return;
        }
        for (std::uint32_t c : v_.tree.children_of(node))
            if (v_.is_node(c)) returns(t, View::node_of(c));
    }

    // The values an expression can have.
    void values(Targets& t, std::uint32_t node) {
        switch (v_.kind(node)) {
            case Kind::PathExpr:
                if (!variant(t, node)) add_target(t, "any");
                return;
            case Kind::CallExpr: {
                const std::uint32_t at = v_.node_position(node);
                if (at != kNone && variant(t, View::node_of(v_.child(node, at)))) return;
                if (!follow(t, node)) add_target(t, "any");
                return;
            }
            case Kind::WaitExpr: {
                const std::uint32_t call = v_.find(node, Kind::CallExpr);
                if (call == kNone || !follow(t, call)) add_target(t, "any");
                return;
            }
            case Kind::RaceExpr:
            case Kind::MatchExpr: {
                const std::uint32_t arms = v_.find(node, Kind::ArmList);
                if (arms == kNone) return;
                for (std::uint32_t c : v_.tree.children_of(arms)) {
                    if (!v_.is_node(c)) continue;
                    const std::uint32_t arm = View::node_of(c);
                    const std::uint32_t at = v_.last_node_position(arm);
                    if (at != kNone) values(t, View::node_of(v_.child(arm, at)));
                }
                return;
            }
            case Kind::IfExpr:
            case Kind::IfLetExpr:
            case Kind::ElseClause:
                for (std::uint32_t c : v_.tree.children_of(node))
                    if (v_.is_node(c)) {
                        const Kind k = v_.child_kind(c);
                        if (k == Kind::Block || k == Kind::ElseClause || k == Kind::IfExpr || k == Kind::IfLetExpr)
                            values(t, View::node_of(c));
                    }
                return;
            case Kind::Block: {
                const std::uint32_t at = v_.last_node_position(node);
                if (at == kNone) return;
                const std::uint32_t last = View::node_of(v_.child(node, at));
                if (v_.kind(last) == Kind::ExprStmt) {
                    const std::uint32_t head = cards::head_of(v_, last);
                    if (head != kNone) values(t, head);
                }
                return;
            }
            case Kind::LoopStmt:
            case Kind::ReturnStmt:
            case Kind::BreakStmt:
            case Kind::ContinueStmt:
            case Kind::AssignStmt: return;
            default: add_target(t, "any"); return;
        }
    }

    bool same_text(std::uint32_t a, std::uint32_t b) {
        auto left = format_range(v_.tree, a, 0, v_.count(a));
        auto right = format_range(v_.tree, b, 0, v_.count(b));
        if (!left || !right) failed_ = true;
        return left && right && view(*left) == view(*right);
    }

    void assignments(Targets& t, std::uint32_t node, std::uint32_t subject) {
        if (v_.kind(node) == Kind::AssignStmt) {
            const std::uint32_t target = v_.node_position(node);
            const std::uint32_t value = v_.last_node_position(node);
            if (target != kNone && value != kNone && same_text(View::node_of(v_.child(node, target)), subject)) {
                if (v_.position_of_text(node, "=") != kNone) values(t, View::node_of(v_.child(node, value)));
                else add_target(t, "any");
            }
        }
        for (std::uint32_t c : v_.tree.children_of(node))
            if (v_.is_node(c)) assignments(t, View::node_of(c), subject);
    }

    void diagram(std::uint32_t match) {
        const std::uint32_t at = v_.node_position(match);
        if (at == kNone) return;
        const std::uint32_t subject = View::node_of(v_.child(match, at));
        const std::uint32_t enumeration = enum_of(subject);
        const std::uint32_t members = enumeration == kNone ? kNone : v_.find(enumeration, Kind::MemberList);
        const std::uint32_t arms = v_.find(match, Kind::ArmList);
        if (members == kNone || arms == kNone) return;
        out_.key("diagram"), out_.begin_object();
        out_.key("states"), out_.begin_array();
        for (std::uint32_t c : v_.tree.children_of(members))
            if (v_.is_node(c)) out_.string(v_.name_of(View::node_of(c)));
        out_.end_array();
        out_.key("transitions"), out_.begin_array();
        for (std::uint32_t c : v_.tree.children_of(arms)) {
            if (!v_.is_node(c)) continue;
            const std::uint32_t arm = View::node_of(c);
            const std::uint32_t pattern = v_.find(arm, Kind::Pattern);
            if (pattern == kNone) continue;
            std::string_view from = "any";
            // the variant is the last name before any `(`
            for (std::uint32_t part : v_.tree.children_of(pattern)) {
                if (v_.text(part) == "(") break;
                if (!v_.is_node(part) && v_.tree.tokens[part].kind == Kind::Ident && v_.text(part) != "_") from = v_.text(part);
            }
            Targets targets(v_.tree.text.allocator());
            targets.enumeration = v_.name_of(enumeration);
            assignments(targets, arm, subject);
            for (std::string_view to : targets.names) {
                out_.begin_object();
                out_.key("from"), out_.string(from);
                out_.key("to"), out_.string(to);
                out_.end_object();
            }
        }
        out_.end_array();
        out_.end_object();
    }

    View v_;
    json::Writer out_;
    Text id_;
    std::uint32_t item_ = kNone;  // the routine whose cards are being written
    bool in_loop_ = false;
    bool failed_ = false;
};

}  // namespace

Expected<Text> cards_json(const Tree& tree, std::string_view file_name) {
    if (tree.has_errors()) return Error{ErrorCode::Syntax, "the source has syntax errors"};
    CardWriter writer(tree);
    return writer.run(file_name);
}

}  // namespace stone
