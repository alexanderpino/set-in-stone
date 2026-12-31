#include "cards_common.hpp"

namespace stone::cards {

std::uint32_t head_of(const View& v, std::uint32_t element) {
    std::uint32_t at = kNone;
    switch (v.kind(element)) {
        case Kind::LetStmt:
        case Kind::AssignStmt:
        case Kind::ExprStmt: at = v.last_node_position(element); break;
        case Kind::MatchArm:
        case Kind::RaceArm: {
            at = v.last_node_position(element);
            if (at == kNone) return kNone;
            const std::uint32_t body = View::node_of(v.child(element, at));
            if (v.kind(body) == Kind::AssignStmt) return head_of(v, body);
            if (v.kind(body) == Kind::Block || v.kind(body) == Kind::Pattern || v.kind(body) == Kind::ReturnStmt ||
                v.kind(body) == Kind::BreakStmt || v.kind(body) == Kind::ContinueStmt)
                return kNone;
            return body;
        }
        default: return kNone;
    }
    if (at == kNone) return kNone;
    const std::uint32_t head = View::node_of(v.child(element, at));
    return v.kind(head) == Kind::Type ? kNone : head;
}

std::uint32_t wait_of(const View& v, std::uint32_t head) {
    if (head == kNone) return kNone;
    if (v.kind(head) == Kind::WaitExpr) return head;
    if (v.kind(head) != Kind::CallExpr) return kNone;
    const std::uint32_t arguments = v.find(head, Kind::ArgList);
    return arguments == kNone ? kNone : v.find(arguments, Kind::WaitExpr);
}

namespace {

void wait_slots(const View& v, std::uint32_t wait, Slots& out) {
    const std::uint32_t at = v.node_position(wait);
    const std::uint32_t word = v.position_of_name(wait);
    // `until`, `some` and `on` precede the node; `tick` and `forever` stand alone.
    if (word != kNone && (at == kNone || word < at)) {
        const std::string_view name = v.text(v.child(wait, word));
        if (at == kNone) return;
        out.add(name == "until" ? "condition" : name == "some" ? "value" : "event", wait, at);
        if (name == "on") return;
        const std::uint32_t every = v.position_of_kind(wait, Kind::EveryClause);
        if (every != kNone) {
            const std::uint32_t clause = View::node_of(v.child(wait, every));
            out.add("every", clause, v.node_position(clause));
        } else {
            out.add("every", wait, v.count(wait), 0);
        }
        return;
    }
    if (at == kNone) return;
    out.add(v.child_kind(v.child(wait, at)) == Kind::CallExpr ? "call" : "duration", wait, at);
}

// `condition`, then `condition_2`, ... for the `else if` branches.
void condition_slots(const View& v, std::uint32_t branch, Slots& out) {
    for (std::uint32_t n = 1; branch != kNone && n <= kMaxConditions; ++n) {
        char name[16] = "condition";
        if (n > 1) {
            name[9] = '_';
            std::to_chars(name + 10, name + 15, n);
        }
        out.add(name, branch, v.node_position(branch));
        const std::uint32_t other = v.find(branch, Kind::ElseClause);
        branch = other == kNone ? kNone : v.find(other, Kind::IfExpr);
    }
}

// Fields of the head expression; false when it is a plain expression.
bool head_slots(const View& v, std::uint32_t head, Slots& out) {
    if (const std::uint32_t wait = wait_of(v, head); wait != kNone) {
        wait_slots(v, wait, out);
        return true;
    }
    switch (v.kind(head)) {
        case Kind::IfExpr: condition_slots(v, head, out); return true;
        case Kind::IfLetExpr: {
            const std::uint32_t pattern = v.node_position(head);
            out.add("pattern", head, pattern);
            if (pattern != kNone) out.add("value", head, v.node_position(head, pattern + 1));
            return true;
        }
        case Kind::MatchExpr: out.add("subject", head, v.node_position(head)); return true;
        case Kind::RaceExpr:
        case Kind::SyncExpr:
        case Kind::LoopStmt: return true;
        default: return false;
    }
}

void param_slots(const View& v, std::uint32_t item, Slots& out) {
    out.add("bind", item, v.position_of_name(item));
    out.add("type", item, v.position_of_kind(item, Kind::Type));
    const std::uint32_t equals = v.position_of_text(item, "=");
    if (equals != kNone) out.add("value", item, v.node_position(item, equals));
    const std::uint32_t range = v.annotation(item, "range");
    if (range == kNone) return;
    const std::uint32_t low = v.node_position(range);
    out.add("min", range, low);
    if (low != kNone) out.add("max", range, v.node_position(range, low + 1));
}

}  // namespace

void slots_of(const View& v, std::uint32_t element, Slots& out) {
    switch (v.kind(element)) {
        case Kind::LetItem: return param_slots(v, element, out);
        case Kind::LetStmt: {
            out.add("bind", element, v.position_of_name(element));
            const std::uint32_t head = head_of(v, element);
            if (head != kNone && !head_slots(v, head, out)) out.add("value", element, v.last_node_position(element));
            return;
        }
        case Kind::AssignStmt: {
            out.add("target", element, v.node_position(element));
            const std::uint32_t head = head_of(v, element);
            if (head != kNone && !head_slots(v, head, out)) out.add("value", element, v.last_node_position(element));
            return;
        }
        case Kind::ExprStmt: {
            const std::uint32_t head = head_of(v, element);
            if (head != kNone) head_slots(v, head, out);
            return;
        }
        case Kind::ReturnStmt: out.add("value", element, v.node_position(element)); return;
        case Kind::HoldStmt: {
            const std::uint32_t target = v.node_position(element);
            out.add("target", element, target);
            if (target != kNone) out.add("value", element, v.node_position(element, target + 1));
            return;
        }
        case Kind::CheckpointStmt: out.add("name", element, v.position_of_name(element)); return;
        case Kind::ForStmt:
            out.add("bind", element, v.position_of_name(element));
            out.add("subject", element, v.node_position(element));
            return;
        case Kind::WhileStmt: out.add("condition", element, v.node_position(element)); return;
        case Kind::MatchArm:
        case Kind::RaceArm: {
            if (v.kind(element) == Kind::MatchArm) out.add("pattern", element, v.node_position(element));
            else out.add("label", element, v.position_of_name(element));
            const std::uint32_t at = v.last_node_position(element);
            if (at == kNone) return;
            const std::uint32_t body = View::node_of(v.child(element, at));
            if (v.kind(body) == Kind::ReturnStmt || v.kind(body) == Kind::AssignStmt) return slots_of(v, body, out);
            const std::uint32_t head = head_of(v, element);
            if (head != kNone && !head_slots(v, head, out)) out.add("value", element, at);
            return;
        }
        default: return;
    }
}

}  // namespace stone::cards
