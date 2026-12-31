// Types every expression and checks the rules that are local to one place: rules 2, 3, 6, 7, 9 (parts), 10, 11,
// 13, 16 to 18, 21 and B9.
#include <algorithm>
#include <charconv>
#include <cmath>

#include "internal.hpp"

namespace stone::checking {
namespace {

enum class Context : std::uint8_t { Fn, Behavior, Flow, System, Constant, Contract };

constexpr TypeId kAny = kNoIndex;  // no expected type

struct PathKey {  // a place: a local or a component of self, then field names; an index stops the path
    std::uint32_t local = kNoIndex;
    std::string_view self_component;
    std::string_view fields[4];
    std::uint32_t depth = 0;
};

bool overlaps(const PathKey& a, const PathKey& b) {
    if (a.local != b.local || a.self_component != b.self_component) return false;
    for (std::uint32_t i = 0; i < a.depth && i < b.depth; ++i)
        if (a.fields[i] != b.fields[i]) return false;
    return true;
}

std::uint32_t distance(std::string_view a, std::string_view b) {
    constexpr std::size_t kLongest = 32;
    if (a.size() >= kLongest || b.size() >= kLongest) return 99;
    std::uint32_t row[kLongest + 1];
    for (std::size_t j = 0; j <= b.size(); ++j) row[j] = static_cast<std::uint32_t>(j);
    for (std::size_t i = 1; i <= a.size(); ++i) {
        std::uint32_t above_left = row[0];
        row[0] = static_cast<std::uint32_t>(i);
        for (std::size_t j = 1; j <= b.size(); ++j) {
            const std::uint32_t above = row[j];
            std::uint32_t best = above_left + (a[i - 1] == b[j - 1] ? 0u : 1u);
            if (above + 1 < best) best = above + 1;
            if (row[j - 1] + 1 < best) best = row[j - 1] + 1;
            row[j] = best;
            above_left = above;
        }
    }
    return row[b.size()];
}

struct BuiltinName {
    const char* name;
    Builtin id;
};
constexpr BuiltinName kFunctions[] = {
    {"min", Builtin::Min},       {"max", Builtin::Max},           {"now", Builtin::Now},
    {"alive", Builtin::Alive},   {"random", Builtin::Random},     {"near", Builtin::Near},
    {"all", Builtin::All},       {"dt", Builtin::Dt},             {"seconds", Builtin::Seconds},
    {"dot", Builtin::Dot},       {"cross", Builtin::Cross},       {"length", Builtin::Length},
    {"distance", Builtin::Distance}, {"normalize", Builtin::Normalize}, {"lerp", Builtin::Lerp},
    {"slerp", Builtin::Slerp},   {"rotate", Builtin::Rotate},     {"f32", Builtin::ToF32},
    {"u32", Builtin::ToU32},     {"i32", Builtin::ToI32},         {"i64", Builtin::ToI64},
    {"u64", Builtin::ToU64},     {"f64", Builtin::ToF64}};

struct Body {
    Checker& c;
    CheckedModule& m;
    std::uint32_t file = 0;
    Context context = Context::Constant;
    std::uint32_t routine = kNoIndex;
    std::uint32_t self_state = kNoIndex;  // state or asset whose fields are bare names (invariant, asset requires)
    TypeId result_type = 0;
    Vec<std::uint32_t> scope;   // locals that can be named, innermost last
    Vec<std::uint32_t> typed;   // nodes of this body, for settling variables
    bool block_failed = false;
    bool body_failed = false;
    int loop_depth = 0;
    int sync_floor = -1;        // loop depth at the innermost sync arm, or -1
    int arm_depth = 0;
    int block_depth = 0;
    bool pure_state = false;       // inside `invariant` or an asset's `requires`
    bool state_invariant = false;
    bool no_fix = false;           // the value being checked sits where a rewrite would not compile
    std::uint32_t range_head = kNoIndex;  // the only place a range may stand
    HashIndex local_names;         // parallel to `scope`
    struct Range_ {
        std::uint32_t file, annotation, lo, hi, value;
        TypeId type;
    };
    bool undecided = false;        // the last exhaustiveness check gave up
    Vec<Range_> ranges;            // `@range` annotations still to judge
    Vec<std::uint32_t> order;      // constants, each after the ones it names
    struct Value {
        double real = 0;
        std::int64_t whole = 0;
    };
    struct Slot {
        Value value;
        bool known = false;
    };
    Vec<Slot> worked_out;          // by declaration
    Vec<std::uint8_t> broken;      // by declaration: a constant already reported, or built on one
    bool met_broken = false;       // the last value worked out named such a constant

    explicit Body(Checker& checker)
        : c(checker), m(checker.m), scope(checker.m.allocator), typed(checker.m.allocator), local_names(checker.m.allocator), ranges(checker.m.allocator), order(checker.m.allocator),
          worked_out(checker.m.allocator), broken(checker.m.allocator) {}

    void leave(std::size_t mark) {
        scope.truncate(mark);
        local_names.truncate(mark);
    }

    const Tree& tree() const { return m.files[file]->tree; }
    Place place(std::uint32_t node) const { return c.place(file, node); }
    std::string_view source(std::uint32_t node) const {
        const Range r = node_range(tree(), node);
        return tree().source().substr(r.start, r.end - r.start);
    }
    Symbol& symbol(std::uint32_t node) { return m.files[file]->symbols[node]; }

    // ---- errors ----

    void error(const char* code, Place at, std::initializer_list<std::string_view> message, Fix fix = {},
               const char* hint = nullptr, Place declared = {0, 0, 0}) {
        body_failed = true;
        if (block_failed || c.has_error_at(at.file, at.start)) return;
        block_failed = true;
        c.report(code, at, message, fix, hint, declared);
    }

    TypeId record(std::uint32_t node, TypeId t) {
        m.files[file]->types[node] = t;
        if (!typed.push(node)) c.oom = true;
        return t;
    }
    static TypeId basic(TypeKind k) { return Checker::basic(k); }
    TypeId bad() const { return basic(TypeKind::Error); }
    TypeId unit() const { return basic(TypeKind::Unit); }
    TypeKind kind(TypeId t) const { return c.kind(t); }

    Text named(TypeId t) const {
        Text out(m.allocator);
        c.type_name(t, out);
        return out;
    }

    // Reports a mismatch between what a node gives and what its place needs.
    bool require(std::uint32_t node, TypeId got, TypeId want, Place declared = {0, 0, 0}) {
        if (want == kAny || c.assignable(got, want)) return true;
        const Text a = named(got), b = named(want);
        Text replacement(m.allocator);
        TextOut out{replacement};
        Fix fix;
        const Range r = node_range(tree(), node);
        const bool literal = int_literal(node) && c.type(got).kind == TypeKind::Var;
        const bool constant = context == Context::Constant;
        if (no_fix) {
        } else if (literal && c.is_float(want)) {
            out.put(source(node)), out.put(".0");
            fix = {r.start, r.end, view(replacement), "certain"};
        } else if (!constant && c.is_numeric(got) && c.is_numeric(want) && c.type(want).kind != TypeKind::Var) {
            out.put(view(b)), out.put('('), out.put(source(node)), out.put(')');
            fix = {r.start, r.end, view(replacement), "certain"};
        } else if (!constant && kind(want) == TypeKind::Option && c.type(want).a != kNoIndex && kind(got) == kind(c.type(want).a)) {
            out.put("Some("), out.put(source(node)), out.put(')');
            fix = {r.start, r.end, view(replacement), "likely"};
        }
        if (out.failed) c.oom = true;
        error("E0202", place(node), {"expected `", view(b), "`, found `", view(a), "`"}, fix,
              fix.confidence ? nullptr : "give a value of the expected type", declared);
        return false;
    }

    // `12` or `-12`
    bool int_literal(std::uint32_t node) const {
        const Tree& t = tree();
        if (kind_of(t, node) == Kind::UnaryExpr && find_token(t, node, "-") != kNoIndex) node = node_child(t, node);
        if (node == kNoIndex || kind_of(t, node) != Kind::LiteralExpr) return false;
        Children children{t, node};
        for (std::uint32_t child; children.next(child);)
            return !is_node(child) && t.tokens[child].kind == Kind::Int;
        return false;
    }

    // ---- names ----

    std::uint32_t find_local(std::string_view name) const {
        std::uint32_t found = kNoIndex;
        local_names.any(hash_of(name), [&](std::uint32_t local) {
            if (m.locals[local].name != name) return false;
            found = local;  // newest first: the innermost
            return true;
        });
        return found;
    }

    std::uint32_t declare(std::string_view name, TypeId type, std::uint32_t node, Range r, bool is_mut, bool is_param) {
        Local local{};
        local.name = name, local.type = type, local.file = file, local.node = node;
        local.start = r.start, local.end = r.end;
        local.is_mut = is_mut, local.is_param = is_param;
        local.is_state = kind(type) == TypeKind::State;
        const auto index = static_cast<std::uint32_t>(m.locals.size());
        if (!m.locals.push(local) || !scope.push(index) || !local_names.add(hash_of(name), index)) c.oom = true;
        if (routine != kNoIndex) m.routines[routine].local_count = index + 1 - m.routines[routine].first_local;
        return index;
    }

    void unknown(std::string_view name, Range r) {
        std::uint32_t hidden = kNoIndex;
        const std::uint32_t found = c.find_decl(name, file, &hidden);
        if (found == kNoIndex && hidden != kNoIndex) return hidden_name(name, r, hidden);
        std::string_view best;
        std::uint32_t score = 3;
        const auto consider = [&](std::string_view other) {
            const std::uint32_t d = distance(name, other);
            if (d < score && d < name.size()) score = d, best = other;
        };
        // a suggestion compares every name, so large programs go without
        constexpr std::size_t kMostCandidates = 2000;
        if (scope.size() + m.decls.size() <= kMostCandidates) {
            for (std::uint32_t l : scope) consider(m.locals[l].name);
            for (const Decl& d : m.decls)
                if (d.shared || d.file == file) consider(d.name);
        }
        Fix fix;
        if (!best.empty()) fix = {r.start, r.end, best, "likely"};
        error("E0101", {file, r.start, r.end}, {"unknown name `", name, "`"}, fix, "declare it first");
    }

    // A declaration that exists but cannot be seen here.
    void hidden_name(std::string_view name, Range r, std::uint32_t hidden) {
        const Decl& d = m.decls[hidden];
        if (!d.header) {
            error("E0105", {file, r.start, r.end}, {"`", name, "` is local to its file"}, {}, "mark the fn `pub`",
                  c.name_place(d));
            return;
        }
        body_failed = true;
        c.report_missing_use(file, r, hidden);
    }

    // ---- blocks and statements ----

    bool in_routine() const { return context <= Context::System; }

    // The type of a block: of its last expression when `used`, never when it cannot end.
    TypeId block(std::uint32_t node, TypeId expect, bool used) {
        const std::size_t mark = scope.size();
        const bool failed = block_failed;
        block_failed = false;
        ++block_depth;
        const Tree& t = tree();
        std::uint32_t last = kNoIndex;
        Children all{t, node};
        for (std::uint32_t child; all.next(child);)
            if (is_node(child)) last = node_of(child);
        TypeId result = unit();
        bool never = false;
        Children children{t, node};
        for (std::uint32_t child; children.next(child) && !c.oom;) {
            if (!is_node(child)) continue;
            const std::uint32_t statement_node = node_of(child);
            const bool value = used && statement_node == last && kind_of(t, statement_node) == Kind::ExprStmt;
            const TypeId got = statement(statement_node, value ? expect : kAny, value);
            if (kind(got) == TypeKind::Never) never = true;
            else if (value) result = got;
        }
        --block_depth;
        block_failed = failed;
        leave(mark);
        return record(node, never ? basic(TypeKind::Never) : result);
    }

    // What an unused value may not be: a `Result`, or what `push` answers.
    void discard(std::uint32_t node, TypeId got, bool in_arm) {
        const Kind k = kind_of(tree(), node);
        if (k == Kind::IfExpr || k == Kind::IfLetExpr || k == Kind::MatchExpr || k == Kind::Block || k == Kind::RaceExpr) return;
        std::uint32_t inner = node;
        while (kind_of(tree(), inner) == Kind::ParenExpr && node_child(tree(), inner) != kNoIndex) inner = node_child(tree(), inner);
        const Symbol s = symbol(inner);
        const bool push = s.kind == SymbolKind::Method && s.index == static_cast<std::uint32_t>(Builtin::Push);
        if (kind(got) != TypeKind::Result && !push) return;
        Text replacement(m.allocator);
        TextOut out{replacement};
        const Range r = node_range(tree(), node);
        if (in_arm) out.put("{ let _ = "), out.put(source(node)), out.put(" }");
        else out.put("let _ = "), out.put(source(node));
        if (out.failed) c.oom = true;
        error("E0701", place(node), {push ? "`push` gives `false` when the list is full" : "this `Result` is ignored"},
              {r.start, r.end, view(replacement), "certain"});
    }

    TypeId statement(std::uint32_t node, TypeId expect, bool value_used, bool in_arm = false) {
        const Tree& t = tree();
        c.check_annotations(file, node);
        switch (kind_of(t, node)) {
            case Kind::LetStmt: return let_statement(node);
            case Kind::AssignStmt: return assign(node);
            case Kind::ExprStmt: {
                const std::uint32_t e = node_child(t, node);
                if (e == kNoIndex) return unit();
                const TypeId got = expression(e, value_used ? expect : kAny, value_used, true);
                if (!value_used) discard(e, got, in_arm);
                return record(node, got);
            }
            case Kind::ReturnStmt: {
                if (sync_floor >= 0)
                    error("E0604", place(node), {"`return` may not leave a `sync` arm"}, {}, "use `race`, or return after it");
                if (!in_routine()) return unit();
                const std::uint32_t e = node_child(t, node);
                if (e != kNoIndex) {
                    const TypeId got = expression(e, result_type, true, true);
                    require(e, got, result_type, declared_result());
                } else if (kind(result_type) != TypeKind::Unit) {
                    error("E0202", place(node), {"this returns a value"}, {}, "give `return` a value", declared_result());
                }
                return record(node, basic(TypeKind::Never));
            }
            case Kind::BreakStmt: case Kind::ContinueStmt:
                if (loop_depth == 0)
                    error("E0604", place(node), {"there is no loop to leave"}, {}, "remove it");
                else if (sync_floor >= 0 && loop_depth <= sync_floor)
                    error("E0604", place(node), {"`break` and `continue` may not leave a `sync` arm"}, {}, "use `race`");
                return record(node, basic(TypeKind::Never));
            case Kind::HoldStmt: return hold(node);
            case Kind::CheckpointStmt:
                if (!(context == Context::Behavior || context == Context::Flow) || block_depth != 1 || arm_depth != 0 ||
                    loop_depth != 0)
                    error("E0606", place(node), {"`checkpoint` belongs at the top level of a behavior or flow"}, {},
                          "move it between the steps of the script");
                else
                    m.routines[routine].has_checkpoint = true;
                return unit();
            case Kind::ForStmt: return for_statement(node);
            case Kind::WhileStmt: {
                if (context == Context::System)
                    error("E0702", place(node), {"a system does not loop"}, {}, "use `for`, or do one step per tick");
                const std::uint32_t condition = node_child(t, node, 0);
                const std::uint32_t body = find_child(t, node, Kind::Block);
                if (condition != kNoIndex && condition != body)
                    require(condition, expression(condition, basic(TypeKind::Bool), true, false), basic(TypeKind::Bool));
                if (body != kNoIndex) {
                    ++loop_depth;
                    block(body, kAny, false);
                    --loop_depth;
                }
                if (routine != kNoIndex) m.routines[routine].has_loop = true;
                return unit();
            }
            default: return unit();
        }
    }

    Place declared_result() const {
        if (routine == kNoIndex) return {0, 0, 0};
        const Decl& d = m.decls[m.routines[routine].decl];
        const std::uint32_t r = find_child(m.files[d.file]->tree, d.node, Kind::ReturnType);
        return r == kNoIndex ? c.name_place(d) : c.place(d.file, r);
    }

    TypeId let_statement(std::uint32_t node) {
        const Tree& t = tree();
        const std::uint32_t type_node = find_child(t, node, Kind::Type);
        const TypeId declared = type_node != kNoIndex ? c.type_from(file, type_node) : kAny;
        const std::uint32_t name = name_token(t, node);
        std::uint32_t value = kNoIndex;
        Children children{t, node};
        for (std::uint32_t child; children.next(child);)
            if (is_node(child) && node_of(child) != type_node && kind_of(t, node_of(child)) != Kind::Annotation)
                value = node_of(child);
        TypeId got = bad();
        if (value != kNoIndex) {
            got = expression(value, declared, true, true);
            if (declared != kAny) require(value, got, declared, place(type_node));
        }
        if (name == kNoIndex) return unit();
        const std::string_view text = token_name(t, name);
        const TypeId type = declared != kAny ? declared : got;
        if (kind(type) == TypeKind::State)
            error("E0501", place(node), {"a `state` is never copied"}, {}, "use its fields, or pass it to a call");
        if (kind(type) == TypeKind::Unit)
            error("E0202", place(node), {"this has no value to bind"}, {}, "call it as a statement");
        if (text == "_") return record(node, type);
        const std::uint32_t local = declare(text, type, node, token_range(t, name), find_token(t, node, "mut") != kNoIndex, false);
        symbol(node) = {SymbolKind::Local, local, 0};
        return record(node, kind(got) == TypeKind::Never ? got : unit());
    }

    // ---- places ----

    // The path a place expression names; false when it is not a place.
    bool path_of(std::uint32_t node, PathKey& out) {
        const Tree& t = tree();
        const Kind k = kind_of(t, node);
        if (k == Kind::ParenExpr) return path_of(node_child(t, node), out);
        if (k == Kind::NameExpr) {
            const Symbol s = symbol(node);
            if (s.kind != SymbolKind::Local) return false;
            out.local = s.index;
            return true;
        }
        if (k == Kind::IndexExpr) return path_of(node_child(t, node), out);
        if (k != Kind::FieldExpr) return false;
        const std::uint32_t base = node_child(t, node);
        const std::string_view field = name_of(t, node);
        if (base == kNoIndex) return false;
        if (kind_of(t, base) == Kind::NameExpr && find_token(t, base, "self") != kNoIndex) {
            out.self_component = field;
            return true;
        }
        if (!path_of(base, out)) return false;
        if (out.depth < 4) out.fields[out.depth++] = field;
        return true;
    }

    // Reports why `node` may not be written; true when it may.
    bool writable(std::uint32_t node) {
        const Tree& t = tree();
        const Kind k = kind_of(t, node);
        if (k == Kind::ParenExpr || k == Kind::IndexExpr) return writable(node_child(t, node));
        if (k == Kind::NameExpr) {
            const Symbol s = symbol(node);
            if (s.kind == SymbolKind::Local) {
                const Local local = m.locals[s.index];
                if (local.is_mut) return true;
                if (context == Context::System && local.is_param) {
                    error("E0703", place(node), {"a system writes only its `mut` parameters"}, {}, "add `mut` to the parameter",
                          {local.file, local.start, local.end});
                    return false;
                }
                // only a `let` or a parameter can take `mut`
                const Kind declared_as = kind_of(m.files[local.file]->tree, local.node);
                Fix fix;
                if (declared_as == Kind::LetStmt || declared_as == Kind::Param)
                    fix = {local.start, local.start, "mut ", local.is_param ? "likely" : "certain"};
                body_failed = true;
                if (!block_failed && !c.has_error_at(file, place(node).start)) {
                    block_failed = true;
                    // the fix edits the declaration, not the assignment
                    c.report("E0301", place(node), {"`", local.name, "` is not `mut`"}, fix, nullptr,
                             {local.file, local.start, local.end});
                }
                return false;
            }
            if (s.kind == SymbolKind::Decl && m.decls[s.index].kind == DeclKind::Const) {
                error("E0304", place(node), {"a top-level `let` is read-only"}, {}, "copy it into a `let mut`",
                      c.name_place(m.decls[s.index]));
                return false;
            }
            if (s.kind == SymbolKind::None && kind(m.files[file]->types[node]) == TypeKind::Error) return false;
        }
        if (k == Kind::FieldExpr) {
            const std::uint32_t base = node_child(t, node);
            if (base == kNoIndex) return false;
            const Symbol s = symbol(node);
            const bool on_self = kind_of(t, base) == Kind::NameExpr && find_token(t, base, "self") != kNoIndex;
            if (on_self) {
                if (s.kind == SymbolKind::Decl && m.decls[s.index].readonly) {
                    error("E0402", place(node), {"`", name_of(t, node), "` is read-only"}, {}, "change it through a command",
                          c.name_place(m.decls[s.index]));
                    return false;
                }
                return true;
            }
            const TypeKind base_kind = kind(m.files[file]->types[base]);
            if (base_kind == TypeKind::EntityId || (base_kind == TypeKind::Option && s.kind == SymbolKind::Decl)) {
                error("E0402", place(node), {"a script writes only `self` and its own `state`"}, {},
                      "change other entities through a host command");
                return false;
            }
            if (base_kind == TypeKind::Asset) {
                error("E0402", place(node), {"assets are read-only"}, {}, "keep what changes in `state`");
                return false;
            }
            const std::string_view field = name_of(t, node);
            if ((base_kind == TypeKind::Vec2 || base_kind == TypeKind::Vec3) && field.size() > 1) {
                error("E0207", place(node), {"a swizzle only reads"}, {}, "assign one part at a time");
                return false;
            }
            return writable(base);
        }
        error("E0207", place(node), {"this cannot be assigned"}, {}, "assign a name, field or index");
        return false;
    }

    TypeId assign(std::uint32_t node) {
        const Tree& t = tree();
        const std::uint32_t target = node_child(t, node, 0), value = node_child(t, node, 1);
        if (target == kNoIndex || value == kNoIndex) return unit();
        const TypeId to = expression(target, kAny, true, false);
        writable(target);
        std::string_view op = "=";
        Children children{t, node};
        for (std::uint32_t child; children.next(child);)
            if (!is_node(child) && t.tokens[child].kind == Kind::Punct) op = token_name(t, child);
        const TypeId from = expression(value, op == "=" ? to : kAny, true, true);
        if (op == "=") {
            Place declared{0, 0, 0};
            PathKey path;
            if (path_of(target, path) && path.local != kNoIndex && path.depth == 0) {
                const Local local = m.locals[path.local];
                declared = {local.file, local.start, local.end};
            }
            require(value, from, to, declared);
        } else {
            const TypeId result = arithmetic(node, op.substr(0, 1), to, from, kNoIndex, value);
            require(value, result, to);
        }
        return unit();
    }

    TypeId hold(std::uint32_t node) {
        const Tree& t = tree();
        const std::uint32_t target = node_child(t, node, 0), value = node_child(t, node, 1);
        if (context != Context::Behavior) {
            error("E0605", place(node), {"only a behavior holds fields of `self`"}, {}, "hold inside a behavior");
        }
        if (target == kNoIndex) return unit();
        const TypeId to = expression(target, kAny, true, false);
        PathKey path;
        const bool place_of_self = path_of(target, path) && !path.self_component.empty() && path.depth >= 1;
        if (!place_of_self)
            error("E0605", place(target), {"`hold` overrides a field of a component of `self`"}, {}, "write `hold self.Name.field = value`");
        else
            writable(target);
        if (value != kNoIndex) require(value, expression(value, to, true, true), to);
        return unit();
    }

    TypeId for_statement(std::uint32_t node) {
        const Tree& t = tree();
        const std::uint32_t name = name_token(t, node);
        const std::uint32_t over = node_child(t, node, 0);
        const std::uint32_t body = find_child(t, node, Kind::Block);
        TypeId element = bad();
        if (over != kNoIndex && over != body) {
            range_head = over;
            while (kind_of(t, range_head) == Kind::ParenExpr && node_child(t, range_head) != kNoIndex)
                range_head = node_child(t, range_head);
            const TypeId got = expression(over, kAny, true, false);
            const TypeKind k = kind(got);
            if (k == TypeKind::Range || k == TypeKind::List || k == TypeKind::FixedList) element = c.type(got).a;
            else if (k != TypeKind::Error) error("E0207", place(over), {"`for` runs over a range or a list"}, {}, "write `0..n`");
        }
        const std::size_t mark = scope.size();
        if (name != kNoIndex) {
            const std::uint32_t local = declare(token_name(t, name), element, node, token_range(t, name), false, false);
            symbol(node) = {SymbolKind::Local, local, 0};
        }
        if (body != kNoIndex) {
            ++loop_depth;
            block(body, kAny, false);
            --loop_depth;
        }
        leave(mark);
        return unit();
    }

    // ---- expressions ----

    // `waitable`: `wait` may stand here, so a fix may add it.
    TypeId expression(std::uint32_t node, TypeId expect, bool used, bool waitable) {
        const Tree& t = tree();
        switch (kind_of(t, node)) {
            case Kind::LiteralExpr: return literal(node, expect);
            case Kind::ParenExpr: {
                const std::uint32_t inner = node_child(t, node);
                return record(node, inner == kNoIndex ? bad() : expression(inner, expect, used, false));
            }
            case Kind::NameExpr: return name_value(node, expect);
            case Kind::PathExpr: return path_value(node);
            case Kind::ListExpr: return list(node, expect);
            case Kind::StructExpr: return struct_literal(node);
            case Kind::Block: return block(node, expect, used);
            case Kind::UnaryExpr: return unary(node, expect);
            case Kind::BinaryExpr: return binary(node);
            case Kind::FieldExpr: return field(node);
            case Kind::IndexExpr: return index(node);
            case Kind::CallExpr: return call(node, expect, false, waitable);
            case Kind::IfExpr: case Kind::IfLetExpr: return branch(node, expect, used);
            case Kind::MatchExpr: return match(node, expect, used);
            case Kind::RaceExpr: case Kind::SyncExpr: return arms(node, expect, used);
            case Kind::LoopStmt: return loop(node);
            case Kind::WaitExpr: return wait(node);
            case Kind::MutArg: {
                error("E0302", place(node), {"`mut` is written only at a `mut` parameter"}, {}, "remove `mut`");
                return record(node, bad());
            }
            default: return record(node, bad());
        }
    }

    TypeId literal(std::uint32_t node, TypeId expect) {
        const Tree& t = tree();
        std::uint32_t token = kNoIndex;
        Children children{t, node};
        for (std::uint32_t child; children.next(child);) token = child;
        if (token == kNoIndex || is_node(token)) return record(node, bad());
        switch (t.tokens[token].kind) {
            case Kind::Int: return record(node, expect != kAny && c.is_integer(expect) ? expect : c.new_var(1));
            case Kind::Float: return record(node, expect != kAny && c.is_float(expect) ? expect : c.new_var(2));
            case Kind::DurationLit: return record(node, basic(TypeKind::Duration));
            case Kind::AngleLit: return record(node, basic(TypeKind::Angle));
            case Kind::String: {
                if (expect != kAny && kind(expect) == TypeKind::FixedStr) {
                    const std::string_view text = token_name(t, token);
                    std::uint32_t bytes = 0;
                    for (std::size_t i = 1; i + 1 < text.size(); ++i, ++bytes)
                        if (text[i] == '\\') ++i;
                    if (bytes > c.type(expect).count)
                        error("E0210", place(node), {"this text is too long for its `str<N>`"}, {}, "shorten it or raise N");
                    return record(node, expect);
                }
                return record(node, basic(TypeKind::Str));
            }
            default: return record(node, basic(TypeKind::Bool));
        }
    }

    TypeId name_value(std::uint32_t node, TypeId expect) {
        const Tree& t = tree();
        if (find_token(t, node, "self") != kNoIndex) {
            if (context == Context::Behavior) return record(node, basic(TypeKind::EntityId));
            error("E0401", place(node), {"there is no `self` here"}, {},
                  context == Context::Flow ? "a flow has no entity; take an EntityId" : "`self` exists in a behavior");
            return record(node, bad());
        }
        const std::uint32_t name_at = name_token(t, node);
        const std::string_view name = token_name(t, name_at);
        const std::uint32_t local = find_local(name);
        if (local != kNoIndex) {
            symbol(node) = {SymbolKind::Local, local, 0};
            return record(node, m.locals[local].type);
        }
        if (self_state != kNoIndex) {
            const std::uint32_t member = c.find_member(m.decls[self_state], name);
            if (member != kNoIndex) {
                symbol(node) = {SymbolKind::Field, member, 0};
                return record(node, m.members[member].type);
            }
        }
        const std::uint32_t decl = c.find_decl(name, file);
        if (decl != kNoIndex && m.decls[decl].kind == DeclKind::Const && state_invariant) {
            error("E0705", place(node), {"an invariant sees only the state and its assets"}, {}, "keep the value in the state");
            return record(node, m.decls[decl].type);
        }
        if (decl != kNoIndex && m.decls[decl].kind == DeclKind::Const) {
            symbol(node) = {SymbolKind::Decl, decl, 0};
            return record(node, m.decls[decl].type);
        }
        if (name == "None") {
            symbol(node) = {SymbolKind::Builtin, static_cast<std::uint32_t>(Builtin::None), 0};
            const TypeId option = expect != kAny && kind(expect) == TypeKind::Option ? expect
                                                                                     : c.intern(TypeKind::Option, c.new_var());
            return record(node, option);
        }
        if (decl != kNoIndex) {
            error("E0202", place(node), {"`", name, "` is not a value"}, {}, "call it, or use one of its variants",
                  c.name_place(m.decls[decl]));
            return record(node, bad());
        }
        unknown(name, name_at == kNoIndex ? node_range(t, node) : token_range(t, name_at));
        return record(node, bad());
    }

    // The two names of `A::B`.
    void path_parts(std::uint32_t node, std::uint32_t& first, std::uint32_t& second) const {
        const Tree& t = tree();
        first = second = kNoIndex;
        Children children{t, node};
        for (std::uint32_t child; children.next(child);) {
            if (is_node(child) || t.tokens[child].kind != Kind::Ident) continue;
            if (first == kNoIndex) first = child;
            else second = child;
        }
    }

    bool long_path(std::uint32_t node) const {
        const Tree& t = tree();
        int names = 0;
        Children children{t, node};
        for (std::uint32_t child; children.next(child);)
            names += !is_node(child) && t.tokens[child].kind == Kind::Ident ? 1 : 0;
        return names > 2;
    }

    // The variant `Enum::name` names, or kNoIndex after reporting.
    std::uint32_t variant_of(std::uint32_t node, std::uint32_t& enum_decl) {
        const Tree& t = tree();
        std::uint32_t first = kNoIndex, second = kNoIndex;
        path_parts(node, first, second);
        if (first == kNoIndex || second == kNoIndex) return kNoIndex;
        if (long_path(node)) {
            error("E0203", place(node), {"a path is `Type::name`"}, {}, "drop the extra part");
            return kNoIndex;
        }
        const std::string_view type_name = token_name(t, first), variant = token_name(t, second);
        std::uint32_t hidden = kNoIndex;
        enum_decl = c.find_decl(type_name, file, &hidden);
        if (enum_decl == kNoIndex) {
            unknown(type_name, token_range(t, first));
            return kNoIndex;
        }
        const Decl& d = m.decls[enum_decl];
        const std::uint32_t member = d.kind == DeclKind::Enum ? c.find_member(d, variant) : kNoIndex;
        if (member == kNoIndex) {
            const Range r = token_range(t, second);
            error("E0203", {file, r.start, r.end}, {"`", type_name, "` has no variant `", variant, "`"}, {},
                  "name a declared variant", c.name_place(d));
        }
        return member;
    }

    TypeId path_value(std::uint32_t node) {
        const Tree& t = tree();
        std::uint32_t first = kNoIndex, second = kNoIndex;
        path_parts(node, first, second);
        const std::string_view head = token_name(t, first), tail = token_name(t, second);
        if (tail == "ZERO" && (head == "Time" || head == "Duration")) {
            const bool time = head == "Time";
            symbol(node) = {SymbolKind::Builtin, static_cast<std::uint32_t>(time ? Builtin::TimeZero : Builtin::DurationZero), 0};
            return record(node, basic(time ? TypeKind::Time : TypeKind::Duration));
        }
        if (head == "Option" && tail == "None") {
            symbol(node) = {SymbolKind::Builtin, static_cast<std::uint32_t>(Builtin::None), 0};
            return record(node, c.intern(TypeKind::Option, c.new_var()));
        }
        std::uint32_t enum_decl = kNoIndex;
        const std::uint32_t member = variant_of(node, enum_decl);
        if (member == kNoIndex) return record(node, bad());
        if (m.members[member].payload_count != 0)
            error("E0204", place(node), {"`", head, "::", tail, "` needs its values"}, {}, "write them between `(` and `)`");
        symbol(node) = {SymbolKind::Variant, member, enum_decl};
        return record(node, m.decls[enum_decl].type);
    }

    TypeId list(std::uint32_t node, TypeId expect) {
        const Tree& t = tree();
        const bool fixed = expect != kAny && kind(expect) == TypeKind::FixedList;
        const bool known = fixed || (expect != kAny && kind(expect) == TypeKind::List);
        const TypeId element = known ? c.type(expect).a : c.new_var();
        std::uint32_t count = 0;
        Children children{t, node};
        for (std::uint32_t child; children.next(child);) {
            if (!is_node(child)) continue;
            const std::uint32_t item = node_of(child);
            require(item, expression(item, element, true, false), element);
            ++count;
        }
        if (fixed && count > c.type(expect).count)
            error("E0210", place(node), {"more elements than the list holds"}, {}, "raise N");
        return record(node, known ? expect : c.intern(TypeKind::List, element));
    }

    TypeId struct_literal(std::uint32_t node) {
        const Tree& t = tree();
        const std::uint32_t head = node_child(t, node, 0);
        const std::uint32_t members = find_child(t, node, Kind::MemberList);
        if (head == kNoIndex || members == kNoIndex) return record(node, bad());
        const std::uint32_t name_at = name_token(t, head);
        const std::string_view name = token_name(t, name_at);
        static constexpr struct {
            const char* name;
            TypeKind type;
            const char* fields;
        } kBuilt[] = {{"Vec2", TypeKind::Vec2, "xy"}, {"Vec3", TypeKind::Vec3, "xyz"},
                      {"Quat", TypeKind::Quat, "xyzw"}, {"Color", TypeKind::Color, "rgba"}};
        for (const auto& built : kBuilt) {
            if (name != built.name) continue;
            std::uint32_t seen = 0;
            Children entries{t, members};
            const std::string_view fields = built.fields;
            for (std::uint32_t child; entries.next(child);) {
                if (!is_node(child)) continue;
                const std::uint32_t entry = node_of(child);
                const std::string_view key = name_of(t, entry);
                const std::uint32_t value = node_child(t, entry);
                const std::size_t at = key.size() == 1 ? fields.find(key[0]) : std::string_view::npos;
                if (at == std::string_view::npos || (seen & (1u << at)))
                    error("E0203", place(entry), {"`", name, "` has no field `", key, "` to set here"}, {}, "name each part once");
                else
                    seen |= 1u << at;
                if (value != kNoIndex) require(value, expression(value, basic(TypeKind::F32), true, false), basic(TypeKind::F32));
            }
            if (seen != (1u << fields.size()) - 1)
                error("E0204", place(node), {"every part of `", name, "` must be set"}, {}, "add the missing parts");
            return record(node, basic(built.type));
        }
        std::uint32_t hidden = kNoIndex;
        const std::uint32_t decl = c.find_decl(name, file, &hidden);
        if (decl == kNoIndex || (m.decls[decl].kind != DeclKind::Struct && m.decls[decl].kind != DeclKind::Component)) {
            unknown(name, name_at == kNoIndex ? node_range(t, head) : token_range(t, name_at));
            return record(node, bad());
        }
        const Decl d = m.decls[decl];
        symbol(node) = {SymbolKind::Decl, decl, 0};
        std::uint64_t seen = 0;
        Children entries{t, members};
        for (std::uint32_t child; entries.next(child);) {
            if (!is_node(child)) continue;
            const std::uint32_t entry = node_of(child);
            const std::string_view key = name_of(t, entry);
            const std::uint32_t value = node_child(t, entry);
            const std::uint32_t member = c.find_member(d, key);
            if (member == kNoIndex) {
                error("E0203", place(entry), {"`", name, "` has no field `", key, "`"}, {}, "name a declared field",
                      c.name_place(d));
                if (value != kNoIndex) expression(value, kAny, true, false);
                continue;
            }
            const std::uint32_t bit = member - d.first_member;
            if (bit < 64) {
                if (seen & (std::uint64_t{1} << bit)) error("E0102", place(entry), {"`", key, "` is set twice"}, {}, "set it once");
                seen |= std::uint64_t{1} << bit;
            }
            symbol(entry) = {SymbolKind::Field, member, 0};
            const TypeId want = m.members[member].type;
            if (value != kNoIndex)
                require(value, expression(value, want, true, false), want, c.place(m.members[member].file, m.members[member].node));
        }
        for (std::uint32_t i = 0; i < d.member_count && i < 64; ++i)
            if (!(seen & (std::uint64_t{1} << i)) && !m.members[d.first_member + i].has_default)
                error("E0204", place(node), {"`", m.members[d.first_member + i].name, "` is not set"}, {}, "set every field without a default",
                      c.place(m.members[d.first_member + i].file, m.members[d.first_member + i].node));
        return record(node, d.type);
    }

    TypeId unary(std::uint32_t node, TypeId expect) {
        const Tree& t = tree();
        const std::uint32_t inner = node_child(t, node);
        if (inner == kNoIndex) return record(node, bad());
        if (find_token(t, node, "!") != kNoIndex) {
            require(inner, expression(inner, basic(TypeKind::Bool), true, false), basic(TypeKind::Bool));
            return record(node, basic(TypeKind::Bool));
        }
        const TypeId got = expression(inner, expect, true, false);
        if (kind_of(t, inner) == Kind::LiteralExpr) symbol(inner).extra = 1;  // negated: one more value fits
        if (c.type(got).kind == TypeKind::Var && c.type(got).constraint == 1) m.types[c.resolve(got)].constraint = 3;
        const TypeKind k = kind(got);
        const bool ok = c.is_float(got) || k == TypeKind::I32 || k == TypeKind::I64 || k == TypeKind::Vec2 || k == TypeKind::Vec3 ||
                        k == TypeKind::Angle || k == TypeKind::Duration || k == TypeKind::Error ||
                        (k == TypeKind::Var && c.type(got).constraint == 3);
        if (!ok) error("E0207", place(node), {"this cannot be negated"}, {}, "only signed numbers, vectors, angles and durations");
        if (!ok && kind_of(t, inner) == Kind::LiteralExpr) symbol(inner).extra = 2;  // one error is enough
        return record(node, got);
    }

    // The result of `l op r` for `+ - * / %`; the operand nodes are kNoIndex when they are not single expressions.
    TypeId arithmetic(std::uint32_t node, std::string_view op, TypeId l, TypeId r, std::uint32_t lhs, std::uint32_t rhs) {
        const TypeKind a = kind(l), b = kind(r);
        const TypeKind add_like = TypeKind::Error;
        if (a == add_like || b == add_like) return bad();
        const bool sum = op == "+" || op == "-";
        const bool vector_a = a == TypeKind::Vec2 || a == TypeKind::Vec3, vector_b = b == TypeKind::Vec2 || b == TypeKind::Vec3;
        if (vector_a || vector_b) {
            if (sum && a == b) return l;
            if ((op == "*" || op == "/") && vector_a && c.is_float(r) && c.unify(r, basic(TypeKind::F32))) return l;
            if (op == "*" && vector_b && c.is_float(l)) {
                Text swapped(m.allocator);
                TextOut out{swapped};
                Fix fix;
                // only an `f32` scalar may stand on the right
                if (lhs != kNoIndex && rhs != kNoIndex && c.unify(l, basic(TypeKind::F32))) {
                    const Range whole = node_range(tree(), node);
                    out.put(source(rhs)), out.put(" * "), out.put(source(lhs));
                    fix = {whole.start, whole.end, view(swapped), "certain"};
                }
                if (out.failed) c.oom = true;
                error("E0207", place(node), {"write the vector first: `v * f32`"}, fix, fix.confidence ? nullptr : "swap the two sides");
                return r;
            }
        } else if (a == TypeKind::Time || b == TypeKind::Time) {
            if (op == "-" && a == b) return basic(TypeKind::Duration);
            if (sum && a == TypeKind::Time && b == TypeKind::Duration) return l;
            if (op == "+" && a == TypeKind::Duration && b == TypeKind::Time) return r;
        } else if (a == TypeKind::Duration || a == TypeKind::Angle) {
            if (sum && a == b) return l;
            if (a == TypeKind::Angle && (op == "*" || op == "/") && c.is_float(r) && c.unify(r, basic(TypeKind::F32))) return l;
        } else if (a == TypeKind::Quat) {
            if (op == "*" && b == a) return l;
        } else if (c.is_numeric(l) && c.is_numeric(r)) {
            // an integer literal beside a float wants its `.0`
            if (rhs != kNoIndex && c.is_float(l) && int_literal(rhs) && c.is_integer(r)) return require(rhs, r, l), l;
            if (lhs != kNoIndex && c.is_float(r) && int_literal(lhs) && c.is_integer(l)) return require(lhs, l, r), r;
            if (op == "%" && !(c.is_integer(l) && c.is_integer(r))) {
                error("E0207", place(node), {"`%` works on integers"}, {}, "convert both sides");
                return bad();
            }
            if (c.unify(l, r)) return l;
        }
        const Text x = named(l), y = named(r);
        error("E0207", place(node), {"`", op, "` is not defined for `", view(x), "` and `", view(y), "`"}, {},
              "convert one side");
        return bad();
    }

    // Fixed values and text.
    bool comparable(TypeId t) const {
        const TypeKind k = kind(t);
        return k == TypeKind::Str || k == TypeKind::Error || k == TypeKind::Var || c.storable(t);
    }

    TypeId binary(std::uint32_t node) {
        const Tree& t = tree();
        TypeId left = bad();
        std::uint32_t left_node = kNoIndex;
        std::uint32_t operands = 0;
        {
            Children count{t, node};
            for (std::uint32_t child; count.next(child);) operands += is_node(child) ? 1u : 0u;
        }
        bool first = true;  // `left` is still the first operand itself
        std::string_view op;
        Children children{t, node};
        for (std::uint32_t child; children.next(child);) {
            if (!is_node(child)) {
                op = token_name(t, child);
                continue;
            }
            const std::uint32_t operand = node_of(child);
            if (left_node == kNoIndex) {
                left_node = operand;
                left = expression(operand, kAny, true, false);
                continue;
            }
            if (op == "&&" || op == "||") {
                const TypeId flag = basic(TypeKind::Bool);
                if (left_node != kNoIndex) require(left_node, left, flag);
                require(operand, expression(operand, flag, true, false), flag);
                left = flag;
            } else if (op == "==" || op == "!=") {
                // a literal compared with `str<N>` need not fit in it
                const TypeId right = expression(operand, kind(left) == TypeKind::FixedStr ? basic(TypeKind::Str) : left, true, false);
                const bool text = (kind(left) == TypeKind::Str || kind(left) == TypeKind::FixedStr) &&
                                  (kind(right) == TypeKind::Str || kind(right) == TypeKind::FixedStr);
                if (!text && !c.unify(left, right)) require(operand, right, left);
                else if (!text && !comparable(left)) {
                    const Text x = named(left);
                    error("E0207", place(node), {"`", view(x), "` cannot be compared"}, {}, "compare fixed values or text");
                }
                left = basic(TypeKind::Bool);
            } else if (op == "<" || op == "<=" || op == ">" || op == ">=") {
                const TypeId right = expression(operand, left, true, false);
                const TypeKind k = kind(left);
                const bool ordered = c.is_numeric(left) || k == TypeKind::Time || k == TypeKind::Duration || k == TypeKind::Angle ||
                                     k == TypeKind::Error;
                if (!ordered) {
                    const Text x = named(left);
                    error("E0207", place(node), {"`", view(x), "` has no order"}, {}, "compare numbers, times or angles");
                } else {
                    require(operand, right, left);
                }
                left = basic(TypeKind::Bool);
            } else if (op == "..") {
                if (node != range_head) error("E0207", place(node), {"a range only stands after `in`"}, {}, "loop over it with `for`");
                const TypeId right = expression(operand, left, true, false);
                if (!(c.is_integer(left) || kind(left) == TypeKind::Error)) require(left_node, left, basic(TypeKind::I32));
                require(operand, right, left);
                left = c.intern(TypeKind::Range, left);
            } else {
                const TypeId right = expression(operand, c.is_numeric(left) ? left : kAny, true, false);
                left = arithmetic(node, op, left, right, first && operands == 2 ? left_node : kNoIndex, operand);
            }
            first = false;
        }
        return record(node, left);
    }

    // The component `name`, visible to this file.
    std::uint32_t component(std::string_view name, Range r) {
        std::uint32_t hidden = kNoIndex;
        const std::uint32_t decl = c.find_decl(name, file, &hidden);
        if (decl != kNoIndex && m.decls[decl].kind == DeclKind::Component) return decl;
        if (decl == kNoIndex && hidden != kNoIndex && m.decls[hidden].kind == DeclKind::Component) {
            hidden_name(name, r, hidden);
            return kNoIndex;
        }
        error("E0203", {file, r.start, r.end}, {"`", name, "` is not a component"}, {}, "name a component of the host");
        return kNoIndex;
    }

    TypeId field(std::uint32_t node) {
        const Tree& t = tree();
        const std::uint32_t base = node_child(t, node);
        std::uint32_t name_at = kNoIndex;
        Children children{t, node};
        for (std::uint32_t child; children.next(child);)
            if (!is_node(child) && t.tokens[child].kind == Kind::Ident) name_at = child;
        if (base == kNoIndex || name_at == kNoIndex) return record(node, bad());
        const std::string_view name = token_name(t, name_at);
        const Range r = token_range(t, name_at);
        const bool on_self = kind_of(t, base) == Kind::NameExpr && find_token(t, base, "self") != kNoIndex;
        const TypeId of = expression(base, kAny, true, false);
        const TypeKind k = kind(of);
        if (k == TypeKind::Error) return record(node, bad());
        if (k == TypeKind::EntityId) {
            if (pure_state)
                error("E0705", place(node), {"an invariant sees only the state and its assets"}, {}, "keep the value in the state");
            const std::uint32_t decl = component(name, r);
            if (decl == kNoIndex) return record(node, bad());
            symbol(node) = {SymbolKind::Decl, decl, 0};
            return record(node, on_self ? m.decls[decl].type : c.intern(TypeKind::Option, m.decls[decl].type));
        }
        if (k == TypeKind::Struct || k == TypeKind::Component || k == TypeKind::State || k == TypeKind::Asset ||
            k == TypeKind::Event) {
            const Decl& d = m.decls[c.type(of).decl];
            const std::uint32_t member = c.find_member(d, name);
            if (member != kNoIndex) {
                symbol(node) = {SymbolKind::Field, member, 0};
                return record(node, m.members[member].type);
            }
        }
        if (k == TypeKind::Vec2 || k == TypeKind::Vec3 || k == TypeKind::Quat || k == TypeKind::Color) {
            const std::string_view parts = k == TypeKind::Vec2 ? "xy" : k == TypeKind::Vec3 ? "xyz" : k == TypeKind::Quat ? "xyzw" : "rgba";
            bool ok = !name.empty() && name.size() <= 3;
            for (std::size_t i = 0; i < name.size(); ++i)
                ok = ok && parts.find(name[i]) != std::string_view::npos && name.find(name[i]) == i;
            const bool swizzle = k == TypeKind::Vec2 || k == TypeKind::Vec3;
            if (ok && name.size() == 1) return record(node, basic(TypeKind::F32));
            if (ok && swizzle) return record(node, basic(name.size() == 2 ? TypeKind::Vec2 : TypeKind::Vec3));
        }
        const Text x = named(of);
        error("E0203", {file, r.start, r.end}, {"`", view(x), "` has no field `", name, "`"}, {},
              k == TypeKind::Option ? "`match` it or use `if let` first" : "name a declared field");
        return record(node, bad());
    }

    TypeId index(std::uint32_t node) {
        const Tree& t = tree();
        const std::uint32_t base = node_child(t, node, 0), at = node_child(t, node, 1);
        if (base == kNoIndex || at == kNoIndex) return record(node, bad());
        const TypeId of = expression(base, kAny, true, false);
        const TypeId number = basic(TypeKind::U32);
        require(at, expression(at, number, true, false), number);
        const TypeKind k = kind(of);
        if (k == TypeKind::List || k == TypeKind::FixedList) return record(node, c.type(of).a);
        if (k != TypeKind::Error) error("E0207", place(node), {"only a list has indexes"}, {}, "index a `List`");
        return record(node, bad());
    }

    // ---- calls ----

    struct Args {
        Vec<std::uint32_t> nodes;
        explicit Args(Allocator a) : nodes(a) {}
    };
    void arguments(std::uint32_t call_node, Args& out) {
        const Tree& t = tree();
        const std::uint32_t list_node = find_child(t, call_node, Kind::ArgList);
        if (list_node == kNoIndex) return;
        Children children{t, list_node};
        for (std::uint32_t child; children.next(child);)
            if (is_node(child) && !out.nodes.push(node_of(child))) c.oom = true;
    }

    bool count(std::uint32_t node, const Args& args, std::size_t wanted, Place declared = {0, 0, 0}) {
        if (args.nodes.size() == wanted) return true;
        char digits[24];
        const auto end = std::to_chars(digits, digits + sizeof digits, wanted).ptr;
        error("E0204", place(node), {"this takes ", std::string_view(digits, static_cast<std::size_t>(end - digits)), " arguments"}, {},
              "give each parameter one value", declared);
        for (std::uint32_t a : args.nodes) expression(a, kAny, true, false);
        return false;
    }

    TypeId call(std::uint32_t node, TypeId expect, bool awaited, bool waitable) {
        const Tree& t = tree();
        const std::uint32_t callee = node_child(t, node);
        if (callee == kNoIndex) return record(node, bad());
        Args args(m.allocator);
        arguments(node, args);
        const Kind k = kind_of(t, callee);
        if (k == Kind::FieldExpr) return record(node, method(node, callee, args));
        if (k == Kind::PathExpr) return record(node, construct(node, callee, args, expect));
        if (k != Kind::NameExpr) {
            error("E0207", place(node), {"this cannot be called"}, {}, "call a function by its name");
            return record(node, bad());
        }
        const std::uint32_t name_at = name_token(t, callee);
        const std::string_view name = token_name(t, name_at);
        const Range r = name_at == kNoIndex ? node_range(t, callee) : token_range(t, name_at);
        if (name == "Some" || name == "Ok" || name == "Err") return record(node, wrapper(node, name, args, expect));
        std::uint32_t hidden = kNoIndex;
        const std::uint32_t decl = c.find_decl(name, file, &hidden);
        if (decl != kNoIndex && m.decls[decl].kind >= DeclKind::Fn && m.decls[decl].kind != DeclKind::System) {
            symbol(callee) = {SymbolKind::Decl, decl, 0};
            symbol(node) = {SymbolKind::Decl, decl, 0};
            return record(node, invoke(node, decl, args, awaited, waitable));
        }
        if (decl == kNoIndex) {
            for (const BuiltinName& b : kFunctions)
                if (name == b.name) {
                    symbol(node) = {SymbolKind::Builtin, static_cast<std::uint32_t>(b.id), 0};
                    return record(node, builtin(node, b.id, args, expect));
                }
        }
        unknown(name, r);
        for (std::uint32_t a : args.nodes) expression(a, kAny, true, false);
        return record(node, bad());
    }

    TypeId wrapper(std::uint32_t node, std::string_view name, const Args& args, TypeId expect) {
        const Builtin id = name == "Some" ? Builtin::Some : name == "Ok" ? Builtin::Ok : Builtin::Err;
        symbol(node) = {SymbolKind::Builtin, static_cast<std::uint32_t>(id), 0};
        if (!count(node, args, 1)) return bad();
        const bool option = id == Builtin::Some;
        const TypeKind wanted = option ? TypeKind::Option : TypeKind::Result;
        TypeId type;
        if (expect != kAny && kind(expect) == wanted) {
            type = c.resolve(expect);
        } else {
            type = option ? c.intern(TypeKind::Option, c.new_var()) : c.intern(TypeKind::Result, c.new_var(), c.new_var());
        }
        const TypeId inner = id == Builtin::Err ? c.type(type).b : c.type(type).a;
        const std::uint32_t a = args.nodes[0];
        require(a, argument_value(a, inner), inner);
        return type;
    }

    // A sole argument of a variant may be a `wait`.
    TypeId argument_value(std::uint32_t node, TypeId expect) { return expression(node, expect, true, true); }

    TypeId construct(std::uint32_t node, std::uint32_t callee, const Args& args, TypeId expect) {
        const Tree& t = tree();
        std::uint32_t first = kNoIndex, second = kNoIndex;
        path_parts(callee, first, second);
        const std::string_view head = token_name(t, first), tail = token_name(t, second);
        if (head == "Option" && tail == "Some") return wrapper(node, "Some", args, expect);
        if (head == "Result" && (tail == "Ok" || tail == "Err")) return wrapper(node, tail, args, expect);
        std::uint32_t enum_decl = kNoIndex;
        const std::uint32_t member = variant_of(callee, enum_decl);
        if (member == kNoIndex) {
            for (std::uint32_t a : args.nodes) expression(a, kAny, true, false);
            return bad();
        }
        symbol(callee) = {SymbolKind::Variant, member, enum_decl};
        symbol(node) = {SymbolKind::Variant, member, enum_decl};
        const Member variant = m.members[member];
        if (!count(node, args, variant.payload_count, c.place(variant.file, variant.node))) return m.decls[enum_decl].type;
        for (std::uint32_t i = 0; i < variant.payload_count; ++i) {
            const TypeId want = m.payloads[variant.first_payload + i];
            require(args.nodes[i], args.nodes.size() == 1 ? argument_value(args.nodes[i], want)
                                                          : expression(args.nodes[i], want, true, false),
                    want, c.place(variant.file, variant.node));
        }
        return m.decls[enum_decl].type;
    }

    TypeId method(std::uint32_t node, std::uint32_t callee, const Args& args) {
        const Tree& t = tree();
        const std::uint32_t base = node_child(t, callee);
        std::uint32_t name_at = kNoIndex;
        Children children{t, callee};
        for (std::uint32_t child; children.next(child);)
            if (!is_node(child) && t.tokens[child].kind == Kind::Ident) name_at = child;
        const std::string_view name = token_name(t, name_at);
        const TypeId of = base == kNoIndex ? bad() : expression(base, kAny, true, false);
        const TypeKind k = kind(of);
        const bool list_type = k == TypeKind::List || k == TypeKind::FixedList;
        const Builtin id = name == "len" ? Builtin::Len : name == "push" ? Builtin::Push : name == "remove_at" ? Builtin::RemoveAt
                           : name == "clear" ? Builtin::Clear : Builtin::None;
        if (!list_type || id == Builtin::None) {
            if (k != TypeKind::Error) {
                const Text x = named(of);
                error("E0203", place(callee), {"`", view(x), "` has no method `", name, "`"}, {},
                      "lists have len, push, remove_at and clear");
            }
            for (std::uint32_t a : args.nodes) expression(a, kAny, true, false);
            return bad();
        }
        symbol(node) = {SymbolKind::Method, static_cast<std::uint32_t>(id), 0};
        if (id != Builtin::Len) writable(base);
        const TypeId element = c.type(of).a;
        const TypeId number = basic(TypeKind::U32);
        if (id == Builtin::Len) return count(node, args, 0) ? number : bad();
        if (id == Builtin::Clear) return count(node, args, 0) ? unit() : bad();
        if (!count(node, args, 1)) return bad();
        const std::uint32_t a = args.nodes[0];
        const TypeId want = id == Builtin::Push ? element : number;
        require(a, expression(a, want, true, false), want);
        return id == Builtin::Push ? basic(TypeKind::Bool) : element;
    }

    TypeId invoke(std::uint32_t node, std::uint32_t decl, const Args& args, bool awaited, bool waitable) {
        const Decl d = m.decls[decl];
        const bool script = d.kind == DeclKind::Behavior || d.kind == DeclKind::Flow;
        const bool waits = script || d.kind == DeclKind::Task;
        const Range r = node_range(tree(), node);
        if (context == Context::Flow && d.kind == DeclKind::Behavior)
            error("E0403", place(node), {"a flow cannot call a behavior"}, {}, "call it from a behavior", c.name_place(d));
        if (waits && !awaited) {
            Text replacement(m.allocator);
            TextOut out{replacement};
            out.put("wait "), out.put(source(node));
            if (out.failed) c.oom = true;
            const bool can_fix = waitable && (context == Context::Behavior || context == Context::Flow);
            error("E0601", place(node), {"`", d.name, "` takes time: call it with `wait`"},
                  can_fix ? Fix{r.start, r.end, view(replacement), "certain"} : Fix{}, "`wait` it from a behavior or flow",
                  c.name_place(d));
        } else if (!waits && awaited) {
            error("E0601", place(node), {"`", d.name, "` is done at once: call it without `wait`"}, {}, "remove `wait`",
                  c.name_place(d));
        }
        if (context == Context::Constant || context == Context::Contract) {
            if (!(context == Context::Contract && d.kind == DeclKind::Fn && d.pure))
                error(context == Context::Constant ? "E0304" : "E0705", place(node), {"a constant value is needed here"}, {},
                      "only literals, variants and `pure` functions in contracts");
        }
        if (context == Context::Fn && d.kind != DeclKind::Fn && d.kind != DeclKind::Command)
            error("E0403", place(node), {"a `fn` calls only functions and commands"}, {}, "move the call to a behavior or flow",
                  c.name_place(d));
        if (context == Context::System && d.kind != DeclKind::Fn)
            error("E0703", place(node), {"a system calls only functions"}, {}, "emit commands from a behavior",
                  c.name_place(d));
        TypeId result = d.type;
        if (count(node, args, d.member_count, c.name_place(d))) {
            Vec<std::uint32_t> unmarked(m.allocator);  // `mut` parameters passed without `mut`
            for (std::uint32_t i = 0; i < d.member_count; ++i)
                if (parameter(args.nodes[i], d, i, result) && !unmarked.push(i)) c.oom = true;
            for (std::uint32_t i : unmarked) ask_for_mut(args, d, i);
            overlapping(args, d);
        }
        return result;
    }

    bool mutable_place(std::uint32_t node) const {
        const Tree& t = tree();
        const Kind k = kind_of(t, node);
        if (k == Kind::ParenExpr || k == Kind::IndexExpr || k == Kind::FieldExpr) {
            const std::uint32_t base = node_child(t, node);
            if (base == kNoIndex) return false;
            if (kind_of(t, base) == Kind::NameExpr && find_token(t, base, "self") != kNoIndex) return false;
            // a swizzle such as `.xy` is a copy, not a place
            const TypeKind of = c.kind(m.files[file]->types[base]);
            if (k == Kind::FieldExpr && (of == TypeKind::Vec2 || of == TypeKind::Vec3) && name_of(t, node).size() > 1) return false;
            return mutable_place(base);
        }
        if (k != Kind::NameExpr) return false;
        const Symbol s = m.files[file]->symbols[node];
        return s.kind == SymbolKind::Local && m.locals[s.index].is_mut;
    }

    // What a `mut` argument must meet beyond its type.
    void lend(std::uint32_t value, const Decl& d, const Member& p) {
        if (!writable(value)) return;
        // across a call that waits, only a whole state may be lent out
        const bool waits = d.kind != DeclKind::Fn && d.kind != DeclKind::Command;
        PathKey path;
        const bool whole_state = path_of(value, path) && path.local != kNoIndex && path.depth == 0 &&
                                 kind_of(tree(), value) == Kind::NameExpr && m.locals[path.local].is_state;
        // a script whose own `mut` parameter is no state is already refused where it is declared
        const bool refused_there = (d.kind == DeclKind::Behavior || d.kind == DeclKind::Flow) && kind(p.type) != TypeKind::State;
        if (waits && !whole_state && !refused_there)
            error("E0503", place(value), {"only a whole `state` may be passed as `mut` to a call that waits"}, {},
                  "pass the state and change the field inside");
    }

    // Whether `value`, argument `i`, would be accepted with `mut` in front: the checks themselves, run silently.
    bool may_lend(const Args& args, const Decl& d, std::uint32_t i, std::uint32_t value) {
        const bool blocked = block_failed, failed = body_failed;
        block_failed = true;
        body_failed = false;
        lend(value, d, m.members[d.first_member + i]);
        const bool ok = !body_failed && overlap_of(args, d, i) == kNoIndex;
        block_failed = blocked;
        body_failed = failed;
        return ok;
    }

    void ask_for_mut(const Args& args, const Decl& d, std::uint32_t i) {
        const std::uint32_t node = args.nodes[i];
        const Member p = m.members[d.first_member + i];
        const Range r = node_range(tree(), node);
        Text replacement(m.allocator);
        TextOut out{replacement};
        out.put("mut "), out.put(source(node));
        if (out.failed) c.oom = true;
        Fix fix;
        // inside an arm the new write may clash with another arm, which only the flow pass can tell
        if (arm_depth == 0 && mutable_place(node) && may_lend(args, d, i, node))
            fix = {r.start, r.end, view(replacement), "certain"};
        error("E0302", place(node), {"`", p.name, "` is `mut`: write `mut` at the call"}, fix,
              "pass a `let mut` binding with `mut`", c.place(p.file, p.node));
    }

    // The first other argument that shares storage with the lent argument `i`, or kNoIndex.
    std::uint32_t overlap_of(const Args& args, const Decl& d, std::size_t i) {
        const Tree& t = tree();
        const auto value = [&](std::size_t at) {
            return kind_of(t, args.nodes[at]) == Kind::MutArg ? node_child(t, args.nodes[at]) : args.nodes[at];
        };
        PathKey lent;
        if (i >= d.member_count || !path_of(value(i), lent)) return kNoIndex;
        for (std::size_t j = 0; j < args.nodes.size(); ++j) {
            PathKey used;
            if (i != j && value(j) != kNoIndex && path_of(value(j), used) && overlaps(lent, used))
                return static_cast<std::uint32_t>(j);
        }
        return kNoIndex;
    }

    // True when `mut` is missing at this argument.
    bool parameter(std::uint32_t node, const Decl& d, std::uint32_t i, TypeId& result) {
        const Tree& t = tree();
        const Member p = m.members[d.first_member + i];
        const Place declared = c.place(p.file, p.node);
        if (p.is_enum_argument) {
            const std::uint32_t name_at = kind_of(t, node) == Kind::NameExpr ? name_token(t, node) : kNoIndex;
            const std::uint32_t found = name_at == kNoIndex ? kNoIndex : c.find_decl(token_name(t, name_at), file);
            bool plain = found != kNoIndex && m.decls[found].kind == DeclKind::Enum;
            for (std::uint32_t v = 0; plain && v < m.decls[found].member_count; ++v)
                plain = m.members[m.decls[found].first_member + v].payload_count == 0;
            if (!plain) {
                error("E0202", place(node), {"name an enum whose variants carry no data"}, {}, "declare one and pass its name", declared);
                return false;
            }
            symbol(node) = {SymbolKind::Decl, found, 0};
            record(node, m.decls[found].type);
            if (kind(d.type) == TypeKind::Enum && c.type(d.type).decl == kNoIndex) result = m.decls[found].type;
            return false;
        }
        const bool marked = kind_of(t, node) == Kind::MutArg;
        const std::uint32_t value = marked ? node_child(t, node) : node;
        if (value == kNoIndex) return false;
        const TypeId got = expression(value, p.type, true, false);
        if (marked) record(node, got);
        no_fix = marked || p.is_mut;  // a conversion is not a place
        require(value, got, p.type, declared);
        no_fix = false;
        if (p.is_mut && !marked) return true;
        if (!p.is_mut && marked) {
            const Range r = node_range(t, node);
            error("E0302", place(node), {"`", p.name, "` is not `mut`"}, {r.start, r.end, source(value), "certain"}, nullptr, declared);
        } else if (marked) {
            lend(value, d, p);
        }
        return false;
    }

    void overlapping(const Args& args, const Decl& d) {
        const Tree& t = tree();
        for (std::size_t i = 0; i < args.nodes.size(); ++i) {
            if (kind_of(t, args.nodes[i]) != Kind::MutArg) continue;
            const std::uint32_t j = overlap_of(args, d, i);
            if (j != kNoIndex)
                error("E0303", place(args.nodes[j]), {"a `mut` argument may not overlap another"}, {}, "pass a copy",
                      place(args.nodes[i]));
        }
    }

    // ---- built-ins ----

    TypeId value_of(std::uint32_t node, TypeId expect) {
        const TypeId got = expression(node, expect, true, false);
        if (expect != kAny) require(node, got, expect);
        return got;
    }

    TypeId wrong(std::uint32_t node, std::string_view what) {
        error("E0207", place(node), {what}, {}, "see rule 21");
        return bad();
    }

    TypeId builtin(std::uint32_t node, Builtin id, const Args& args, TypeId expect) {
        const TypeId f32 = basic(TypeKind::F32), vec3 = basic(TypeKind::Vec3), quat = basic(TypeKind::Quat),
                     entity = basic(TypeKind::EntityId), boolean = basic(TypeKind::Bool);
        if (context == Context::Constant) {
            error("E0304", place(node), {"a constant value is needed here"}, {}, "no calls in a top-level `let`");
            return bad();
        }
        if (pure_state && (id == Builtin::Now || id == Builtin::Alive || id == Builtin::Random || id == Builtin::Near ||
                           id == Builtin::All || id == Builtin::Dt)) {
            error("E0705", place(node), {"an invariant sees only the state and its assets"}, {}, "keep the value in the state");
            for (std::uint32_t a : args.nodes) expression(a, kAny, true, false);
            return bad();
        }
        const auto vector = [&](TypeId x) { return kind(x) == TypeKind::Vec2 || kind(x) == TypeKind::Vec3 || kind(x) == TypeKind::Error; };
        const auto& a = args.nodes;
        switch (id) {
            case Builtin::Now: return count(node, args, 0) ? basic(TypeKind::Time) : bad();
            case Builtin::Dt:
                if (context != Context::System)
                    error("E0801", place(node), {"`dt()` exists only in a system"}, {}, "use `seconds(now() - t)`");
                return count(node, args, 0) ? f32 : bad();
            case Builtin::Alive:
                if (!count(node, args, 1)) return bad();
                value_of(a[0], entity);
                return boolean;
            case Builtin::Seconds:
                if (!count(node, args, 1)) return bad();
                value_of(a[0], basic(TypeKind::Duration));
                return f32;
            case Builtin::Min: case Builtin::Max: case Builtin::Random: {
                if (!count(node, args, 2)) return bad();
                const TypeId x = value_of(a[0], expect != kAny && c.is_numeric(expect) ? expect : kAny);
                const TypeId y = value_of(a[1], x);
                const TypeKind k = kind(x);
                const bool ok = c.is_numeric(x) || k == TypeKind::Error ||
                                (id != Builtin::Random && (k == TypeKind::Time || k == TypeKind::Duration || k == TypeKind::Angle));
                (void)y;
                return ok ? x : wrong(node, "`min`, `max` and `random` take numbers");
            }
            case Builtin::Near: case Builtin::All: {
                const std::size_t wanted = id == Builtin::Near ? 3 : 1;
                if (!count(node, args, wanted)) return bad();
                if (id == Builtin::Near) {
                    const TypeId at = value_of(a[0], kAny);
                    if (!vector(at)) require(a[0], at, vec3);
                    value_of(a[1], f32);
                }
                const std::uint32_t last = a[wanted - 1];
                const Tree& t = tree();
                const std::uint32_t name_at = kind_of(t, last) == Kind::NameExpr ? name_token(t, last) : kNoIndex;
                if (name_at == kNoIndex) return wrong(last, "name a component");
                const std::uint32_t decl = component(token_name(t, name_at), token_range(t, name_at));
                if (decl == kNoIndex) return bad();
                symbol(last) = {SymbolKind::Decl, decl, 0};
                record(last, m.decls[decl].type);
                return c.intern(TypeKind::List, entity);
            }
            case Builtin::Dot: case Builtin::Distance: {
                if (!count(node, args, 2)) return bad();
                const TypeId x = value_of(a[0], kAny);
                value_of(a[1], x);
                return vector(x) ? f32 : wrong(node, "this takes two vectors");
            }
            case Builtin::Length: {
                if (!count(node, args, 1)) return bad();
                return vector(value_of(a[0], kAny)) ? f32 : wrong(node, "`length` takes a vector");
            }
            case Builtin::Normalize: {
                if (!count(node, args, 1)) return bad();
                const TypeId x = value_of(a[0], kAny);
                return vector(x) || kind(x) == TypeKind::Quat ? x : wrong(node, "`normalize` takes a vector or a quaternion");
            }
            case Builtin::Cross:
                if (!count(node, args, 2)) return bad();
                value_of(a[0], vec3), value_of(a[1], vec3);
                return vec3;
            case Builtin::Lerp: {
                if (!count(node, args, 3)) return bad();
                const TypeId x = value_of(a[0], kAny);
                value_of(a[1], x), value_of(a[2], f32);
                const TypeKind k = kind(x);
                return vector(x) || c.is_float(x) || k == TypeKind::Color || k == TypeKind::Angle
                           ? x
                           : wrong(node, "`lerp` takes floats, vectors, colors or angles");
            }
            case Builtin::Slerp:
                if (!count(node, args, 3)) return bad();
                value_of(a[0], quat), value_of(a[1], quat), value_of(a[2], f32);
                return quat;
            case Builtin::Rotate:
                if (!count(node, args, 2)) return bad();
                value_of(a[0], quat), value_of(a[1], vec3);
                return vec3;
            default: {
                if (!count(node, args, 1)) return bad();
                const TypeId x = value_of(a[0], kAny);
                if (!c.is_numeric(x) && kind(x) != TypeKind::Error) return wrong(node, "a conversion takes a number");
                const TypeKind to = id == Builtin::ToF32 ? TypeKind::F32 : id == Builtin::ToU32 ? TypeKind::U32
                                    : id == Builtin::ToI32 ? TypeKind::I32 : id == Builtin::ToI64 ? TypeKind::I64
                                    : id == Builtin::ToU64 ? TypeKind::U64 : TypeKind::F64;
                return basic(to);
            }
        }
    }

    // ---- control flow ----

    TypeId join(std::uint32_t node, TypeId a, TypeId b) {
        if (kind(a) == TypeKind::Never) return b;
        if (kind(b) == TypeKind::Never) return a;
        if (!c.unify(a, b)) require(node, b, a);
        return a;
    }

    TypeId branch(std::uint32_t node, TypeId expect, bool used) {
        const Tree& t = tree();
        const bool is_let = kind_of(t, node) == Kind::IfLetExpr;
        const std::uint32_t body = find_child(t, node, Kind::Block);
        const std::uint32_t other = find_child(t, node, Kind::ElseClause);
        const std::size_t mark = scope.size();
        const TypeId flag = basic(TypeKind::Bool);
        if (is_let) {
            const std::uint32_t pattern = find_child(t, node, Kind::Pattern);
            const std::uint32_t subject = node_child(t, node, 1);
            const TypeId of = subject != kNoIndex && subject != body ? expression(subject, kAny, true, true) : bad();
            const TypeKind k = kind(of);
            if (k != TypeKind::Option && k != TypeKind::Result && k != TypeKind::Error)
                error("E0209", place(node), {"`if let` works on `Option` and `Result`"}, {}, "use `match`");
            if (pattern != kNoIndex) check_pattern(pattern, of);
        } else {
            const std::uint32_t condition = node_child(t, node, 0);
            if (condition != kNoIndex && condition != body) require(condition, expression(condition, flag, true, true), flag);
        }
        const bool value = used && other != kNoIndex;
        TypeId result = body == kNoIndex ? unit() : block(body, value ? expect : kAny, value);
        leave(mark);
        if (other != kNoIndex) {
            const std::uint32_t inner = node_child(t, other);
            TypeId second = unit();
            if (inner != kNoIndex) second = expression(inner, value ? (expect != kAny ? expect : result) : kAny, value, false);
            record(other, second);
            if (value) result = join(inner == kNoIndex ? node : inner, result, second);
            else if (!(kind(result) == TypeKind::Never && kind(second) == TypeKind::Never)) result = unit();
        } else {
            result = unit();
        }
        return record(node, result);
    }

    TypeId arm_body(std::uint32_t arm, TypeId expect, bool used) {
        const Tree& t = tree();
        std::uint32_t body = kNoIndex;
        Children children{t, arm};
        for (std::uint32_t child; children.next(child);) {
            if (!is_node(child)) continue;
            const Kind k = kind_of(t, node_of(child));
            if (k != Kind::Annotation && k != Kind::Pattern) body = node_of(child);
        }
        if (body == kNoIndex) return unit();
        const bool failed = block_failed;
        block_failed = false;
        ++arm_depth;
        TypeId got;
        switch (kind_of(t, body)) {
            case Kind::ReturnStmt: case Kind::BreakStmt: case Kind::ContinueStmt: case Kind::AssignStmt:
                got = statement(body, kAny, false);
                break;
            default:
                got = expression(body, used ? expect : kAny, used, true);
                if (!used) discard(body, got, true);
        }
        --arm_depth;
        block_failed = failed;
        return record(arm, got);
    }

    TypeId match(std::uint32_t node, TypeId expect, bool used) {
        const Tree& t = tree();
        const std::uint32_t subject = node_child(t, node, 0);
        const std::uint32_t list = find_child(t, node, Kind::ArmList);
        const TypeId of = subject != kNoIndex && subject != list ? expression(subject, kAny, true, true) : bad();
        if (list == kNoIndex) return record(node, bad());
        Vec<std::uint32_t> patterns(m.allocator);
        TypeId result = basic(TypeKind::Never);
        TypeId wanted = expect;
        Children children{t, list};
        for (std::uint32_t child; children.next(child) && !c.oom;) {
            if (!is_node(child)) continue;
            const std::uint32_t arm = node_of(child);
            c.check_annotations(file, arm);
            const std::size_t mark = scope.size();
            const std::uint32_t pattern = find_child(t, arm, Kind::Pattern);
            if (pattern != kNoIndex) {
                check_pattern(pattern, of);
                if (!patterns.push(pattern)) c.oom = true;
            }
            const TypeId got = arm_body(arm, wanted, used);
            if (used) {
                result = join(arm, result, got);
                if (wanted == kAny && kind(result) != TypeKind::Never) wanted = result;
            } else if (kind(got) != TypeKind::Never) {
                result = unit();
            }
            leave(mark);
        }
        Matrix matrix(m.allocator);
        matrix.width = 1;
        for (std::uint32_t pattern : patterns) {
            if (!matrix.cells.push(pattern)) c.oom = true;
            ++matrix.rows;
        }
        Vec<TypeId> column_types(m.allocator);
        if (!column_types.push(of)) c.oom = true;
        std::uint64_t budget = 4'000'000;
        undecided = false;
        Text missing(m.allocator);
        if (kind(of) != TypeKind::Error && !block_failed && !exhaustive(matrix, column_types, budget, &missing)) {
            const Place at = place(subject == kNoIndex ? node : subject);
            if (undecided)
                error("E0205", at, {"this match is too large to decide; add a `_` arm"}, {}, "add a `_` arm");
            else
                error("E0205", at, {"missing case: `", view(missing), "`"}, {}, "add the arm, or `_`");
        }
        return record(node, result);
    }

    TypeId arms(std::uint32_t node, TypeId expect, bool used) {
        const Tree& t = tree();
        const bool race = kind_of(t, node) == Kind::RaceExpr;
        const std::uint32_t list = find_child(t, node, Kind::ArmList);
        if (context != Context::Behavior && context != Context::Flow)
            error("E0601", place(node), {"`race` and `sync` belong in a behavior or flow"}, {}, "move it there");
        if (list == kNoIndex) return record(node, bad());
        if (node_child(t, list) == kNoIndex) {
            error("E0601", place(node), {"`race` and `sync` need at least one arm"}, {}, "add an arm");
            return record(node, unit());
        }
        TypeId result = basic(TypeKind::Never);
        TypeId wanted = expect;
        const bool value = used && race;
        Children children{t, list};
        for (std::uint32_t child; children.next(child) && !c.oom;) {
            if (!is_node(child)) continue;
            const std::uint32_t arm = node_of(child);
            c.check_annotations(file, arm);
            const std::size_t mark = scope.size();
            const int floor = sync_floor;
            if (!race) sync_floor = loop_depth;
            const TypeId got = arm_body(arm, wanted, value);
            sync_floor = floor;
            if (value) {
                result = join(arm, result, got);
                if (wanted == kAny && kind(result) != TypeKind::Never) wanted = result;
            } else if (kind(got) != TypeKind::Never) {
                result = unit();
            }
            leave(mark);
        }
        if (!race && used && expect != kAny) return record(node, unit());
        return record(node, result);
    }

    // True when a `break` inside `node` leaves the loop around it.
    bool breaks(std::uint32_t node) const {
        const Tree& t = tree();
        const Kind k = kind_of(t, node);
        if (k == Kind::BreakStmt) return true;
        if (k == Kind::LoopStmt || k == Kind::WhileStmt || k == Kind::ForStmt) return false;
        for (std::uint32_t child : t.children_of(node))
            if (is_node(child) && breaks(node_of(child))) return true;
        return false;
    }

    TypeId loop(std::uint32_t node) {
        const Tree& t = tree();
        const std::uint32_t body = find_child(t, node, Kind::Block);
        if (context == Context::System)
            error("E0702", place(node), {"a system does not loop"}, {}, "use `for`, or do one step per tick");
        if (routine != kNoIndex) m.routines[routine].has_loop = true;
        if (body == kNoIndex) return record(node, unit());
        ++loop_depth;
        block(body, kAny, false);
        --loop_depth;
        return record(node, breaks(body) ? unit() : basic(TypeKind::Never));
    }

    TypeId wait(std::uint32_t node) {
        const Tree& t = tree();
        if (context != Context::Behavior && context != Context::Flow)
            error(context == Context::System ? "E0702" : "E0601", place(node), {"`wait` belongs in a behavior or flow"}, {},
                  "move the wait there");
        std::string_view form;
        std::uint32_t value = kNoIndex, every = kNoIndex;
        Children children{t, node};
        for (std::uint32_t child; children.next(child);) {
            if (is_node(child)) {
                if (kind_of(t, node_of(child)) == Kind::EveryClause) every = node_of(child);
                else value = node_of(child);
            } else if (t.tokens[child].kind == Kind::Ident) {
                form = token_name(t, child);
            }
        }
        if (every != kNoIndex) {
            const std::uint32_t e = node_child(t, every);
            const TypeId duration = basic(TypeKind::Duration);
            if (e != kNoIndex) require(e, expression(e, duration, true, false), duration);
        }
        if (form == "tick") return record(node, unit());
        if (form == "forever") return record(node, basic(TypeKind::Never));
        if (value == kNoIndex) return record(node, bad());
        if (form == "until") {
            const TypeId flag = basic(TypeKind::Bool);
            require(value, expression(value, flag, true, false), flag);
            return record(node, unit());
        }
        if (form == "some") {
            const TypeId of = expression(value, kAny, true, false);
            if (kind(of) == TypeKind::Option) return record(node, c.type(of).a);
            if (kind(of) != TypeKind::Error) error("E0202", place(value), {"`wait some` waits for an `Option`"}, {}, "use `wait until`");
            return record(node, bad());
        }
        if (form == "on") return record(node, event(value));
        if (kind_of(t, value) == Kind::CallExpr) {
            const std::uint32_t callee = node_child(t, value);
            const std::uint32_t name_at = callee != kNoIndex && kind_of(t, callee) == Kind::NameExpr ? name_token(t, callee) : kNoIndex;
            const std::uint32_t decl = name_at == kNoIndex ? kNoIndex : c.find_decl(token_name(t, name_at), file);
            const bool at_once = decl != kNoIndex && (m.decls[decl].kind == DeclKind::Fn || m.decls[decl].kind == DeclKind::Command);
            if (decl != kNoIndex && m.decls[decl].kind >= DeclKind::Fn && m.decls[decl].kind != DeclKind::System &&
                !(at_once && kind(m.decls[decl].type) == TypeKind::Duration))
                return record(node, call(value, kAny, true, false));
        }
        const TypeId of = expression(value, basic(TypeKind::Duration), true, false);
        if (kind(of) != TypeKind::Duration && kind(of) != TypeKind::Error)
            error("E0601", place(value), {"`wait` takes a duration, `until`, `some`, `on` or a call that takes time"}, {},
                  "write `wait until` for a condition");
        return record(node, unit());
    }

    TypeId event(std::uint32_t node) {
        const Tree& t = tree();
        const bool called = kind_of(t, node) == Kind::CallExpr;
        const std::uint32_t head = called ? node_child(t, node) : node;
        const std::uint32_t name_at = head != kNoIndex && kind_of(t, head) == Kind::NameExpr ? name_token(t, head) : kNoIndex;
        std::uint32_t hidden = kNoIndex;
        const std::uint32_t decl = name_at == kNoIndex ? kNoIndex : c.find_decl(token_name(t, name_at), file, &hidden);
        if (decl == kNoIndex || m.decls[decl].kind != DeclKind::Event) {
            if (name_at != kNoIndex && decl == kNoIndex && hidden != kNoIndex)
                hidden_name(token_name(t, name_at), token_range(t, name_at), hidden);
            else
                error("E0609", place(node), {"`wait on` names an event of the host"}, {}, "write `wait on Name(..)`");
            return bad();
        }
        const Decl d = m.decls[decl];
        symbol(head) = {SymbolKind::Decl, decl, 0};
        Args args(m.allocator);
        if (called) arguments(node, args);
        if (called && args.nodes.size() != d.member_count) {
            error("E0609", place(node), {"give one filter per field of `", d.name, "`, or `_`"}, {}, "use `_` for any value",
                  c.name_place(d));
        } else if (called) {
            for (std::uint32_t i = 0; i < d.member_count; ++i) {
                const std::uint32_t a = args.nodes[i];
                if (kind_of(t, a) == Kind::NameExpr && name_of(t, a) == "_") continue;
                const TypeId want = m.members[d.first_member + i].type;
                require(a, expression(a, want, true, false), want, c.name_place(d));
            }
        }
        return c.intern(TypeKind::List, d.type);
    }

    // ---- patterns ----

    struct Shape {
        std::string_view head;  // `_`, a variant name, `true`, a literal; empty for a binding
        std::uint32_t parts[4];
        std::uint32_t part_count = 0;
        bool irrefutable = false;
    };
    Shape shape(std::uint32_t pattern) const {
        const Tree& t = tree();
        Shape s{};
        Children children{t, pattern};
        for (std::uint32_t child; children.next(child);) {
            if (is_node(child)) {
                if (s.part_count < 4) s.parts[s.part_count] = node_of(child);
                ++s.part_count;
                continue;
            }
            const std::string_view text = token_name(t, child);
            if (text != "(" && text != ")" && text != "::" && text != "-") s.head = text;
        }
        const Symbol symbol_ = m.files[file]->symbols[pattern];
        s.irrefutable = s.head == "_" || symbol_.kind == SymbolKind::Local;
        return s;
    }

    void check_pattern(std::uint32_t pattern, TypeId of) {
        const Tree& t = tree();
        std::uint32_t first = kNoIndex, second = kNoIndex, literal_token = kNoIndex;
        bool parens = false, negative = false;
        Vec<std::uint32_t> parts(m.allocator);
        Children children{t, pattern};
        for (std::uint32_t child; children.next(child);) {
            if (is_node(child)) {
                if (!parts.push(node_of(child))) c.oom = true;
                continue;
            }
            const Kind k = t.tokens[child].kind;
            if (token_name(t, child) == "(") parens = true;
            else if (token_name(t, child) == "-") negative = true;
            else if (k == Kind::Ident) (first == kNoIndex ? first : second) = child;
            else if (k == Kind::Int || k == Kind::Float || k == Kind::String || k == Kind::DurationLit || k == Kind::AngleLit ||
                     token_name(t, child) == "true" || token_name(t, child) == "false")
                literal_token = child;
        }
        record(pattern, of);
        const TypeKind k = kind(of);
        const auto mismatch = [&] {
            const Text x = named(of);
            error("E0209", place(pattern), {"this pattern does not fit `", view(x), "`"}, {}, "match the shape of the value");
        };
        const auto sub = [&](std::uint32_t i, TypeId type) { check_pattern(parts[i], type); };
        if (literal_token != kNoIndex) {
            const Kind lk = t.tokens[literal_token].kind;
            const bool fits = lk == Kind::Int ? c.is_integer(of) : lk == Kind::Float ? c.is_float(of) && !negative ? true : c.is_float(of)
                              : lk == Kind::String ? k == TypeKind::Str || k == TypeKind::FixedStr
                              : lk == Kind::DurationLit ? k == TypeKind::Duration
                              : lk == Kind::AngleLit ? k == TypeKind::Angle : k == TypeKind::Bool;
            if (!fits && k != TypeKind::Error) mismatch();
            else if (lk == Kind::Int && c.type(of).kind != TypeKind::Var && !int_fits(literal_token, k, negative))
                error("E0210", place(pattern), {"this number does not fit its type"}, {}, "use a value of the type");
            return;
        }
        if (first == kNoIndex) return;
        const std::string_view head = token_name(t, first);
        const std::string_view name = second == kNoIndex ? head : token_name(t, second);
        const bool qualified = second != kNoIndex;
        const bool option_name = name == "Some" || name == "None";
        const bool result_name = name == "Ok" || name == "Err";
        if (option_name && (!qualified || head == "Option")) {
            const bool some = name == "Some";
            if (k != TypeKind::Option && k != TypeKind::Error) return mismatch();
            symbol(pattern) = {SymbolKind::Builtin, static_cast<std::uint32_t>(some ? Builtin::Some : Builtin::None), 0};
            if (parts.size() != (some ? 1u : 0u)) return mismatch();
            if (some) sub(0, k == TypeKind::Option ? c.type(of).a : bad());
            return;
        }
        if (result_name && (!qualified || head == "Result")) {
            if (k != TypeKind::Result && k != TypeKind::Error) return mismatch();
            symbol(pattern) = {SymbolKind::Builtin, static_cast<std::uint32_t>(name == "Ok" ? Builtin::Ok : Builtin::Err), 0};
            if (parts.size() != 1) return mismatch();
            sub(0, k != TypeKind::Result ? bad() : name == "Ok" ? c.type(of).a : c.type(of).b);
            return;
        }
        if (!qualified) {
            if (head == "_") return;
            if (k == TypeKind::Enum && c.type(of).decl != kNoIndex) {
                const Decl& d = m.decls[c.type(of).decl];
                const std::uint32_t variant_at = c.find_member(d, head);
                if (variant_at != kNoIndex) {
                    Text replacement(m.allocator);
                    TextOut out{replacement};
                    out.put(d.name), out.put("::"), out.put(head);
                    for (std::uint32_t i = 0; !parens && i < m.members[variant_at].payload_count; ++i)
                        out.put(i == 0 ? "(_" : ", _");
                    if (!parens && m.members[variant_at].payload_count != 0) out.put(')');
                    if (out.failed) c.oom = true;
                    const Range r = token_range(t, first);
                    error("E0209", place(pattern), {"write the variant with its enum"}, {r.start, r.end, view(replacement), "certain"});
                    return;
                }
            }
            if (parens) return mismatch();
            const std::uint32_t local = declare(head, of, pattern, token_range(t, first), false, false);
            symbol(pattern) = {SymbolKind::Local, local, 0};
            return;
        }
        std::uint32_t enum_decl = kNoIndex;
        const std::uint32_t member = variant_of(pattern, enum_decl);
        if (member == kNoIndex) return;
        symbol(pattern) = {SymbolKind::Variant, member, enum_decl};
        if (k != TypeKind::Error && !c.unify(of, m.decls[enum_decl].type)) return mismatch();
        const Member variant = m.members[member];
        if (parts.size() != variant.payload_count) {
            error("E0204", place(pattern), {"`", name, "` carries a different number of values"}, {}, "match each value or `_`",
                  c.place(variant.file, variant.node));
            return;
        }
        for (std::uint32_t i = 0; i < variant.payload_count; ++i) sub(i, m.payloads[variant.first_payload + i]);
    }

    // Rows of patterns, `width` to a row; kNoIndex stands for `_`.
    struct Matrix {
        Vec<std::uint32_t> cells;
        std::uint32_t width = 0, rows = 0;
        explicit Matrix(Allocator a) : cells(a) {}
    };

    struct Constructor {
        std::string_view name;
        std::uint32_t arity;
        std::uint32_t first_payload;  // into `payloads`, for a variant
        TypeId only;                  // the type of the one part of `Some`, `Ok` or `Err`
        std::uint32_t enum_decl;
    };

    std::uint32_t constructors(TypeId of) const {
        switch (kind(of)) {
            case TypeKind::Bool: case TypeKind::Option: case TypeKind::Result: return 2;
            case TypeKind::Enum: return c.type(of).decl == kNoIndex ? 0 : m.decls[c.type(of).decl].member_count;
            default: return 0;
        }
    }
    Constructor constructor(TypeId of, std::uint32_t i) const {
        switch (kind(of)) {
            case TypeKind::Bool: return {i == 0 ? "true" : "false", 0, 0, 0, kNoIndex};
            case TypeKind::Option: return {i == 0 ? "None" : "Some", i, 0, c.type(of).a, kNoIndex};
            case TypeKind::Result: return {i == 0 ? "Ok" : "Err", 1, 0, i == 0 ? c.type(of).a : c.type(of).b, kNoIndex};
            default: {
                const std::uint32_t decl = c.type(of).decl;
                const Member& v = m.members[m.decls[decl].first_member + i];
                return {v.name, v.payload_count, v.first_payload, kNoIndex, decl};
            }
        }
    }

    struct Head {
        std::string_view name;
        std::uint32_t row;
    };

    // Whether the rows cover every value of the column types; `missing` names a case when they do not. Work is
    // bounded: past `budget` the answer is no, which only asks for a `_` arm.
    bool exhaustive(const Matrix& matrix, const Vec<TypeId>& types, std::uint64_t& budget, Text* missing, int depth = 0) {
        if (c.oom) return true;  // the matrix may be incomplete; the check fails anyway
        if (matrix.rows == 0) {
            if (missing != nullptr && !missing->append("_", 1)) c.oom = true;
            return false;
        }
        if (matrix.width == 0) return true;
        // a column of `_` in every row decides nothing: drop those in one step instead of one level each
        if (matrix.width > 1) {
            if (std::uint64_t{matrix.rows} * matrix.width > budget) return undecided = true, false;
            budget -= std::uint64_t{matrix.rows} * matrix.width;
            Vec<std::uint32_t> used(m.allocator);
            for (std::uint32_t i = 0; i < matrix.width; ++i) {
                bool looked_at = false;
                for (std::uint32_t r = 0; !looked_at && r < matrix.rows; ++r) {
                    const std::uint32_t cell = matrix.cells[std::size_t{r} * matrix.width + i];
                    looked_at = cell != kNoIndex && !shape(cell).irrefutable;
                }
                if (looked_at && !used.push(i)) c.oom = true;
            }
            if (used.size() < matrix.width && !c.oom) {
                if (used.empty()) return true;  // there is a row, and it takes everything
                Matrix narrow(m.allocator);
                narrow.width = static_cast<std::uint32_t>(used.size());
                narrow.rows = matrix.rows;
                Vec<TypeId> kept(m.allocator);
                for (std::uint32_t i : used)
                    if (!kept.push(types[i])) c.oom = true;
                for (std::uint32_t r = 0; r < matrix.rows; ++r)
                    for (std::uint32_t i : used)
                        if (!narrow.cells.push(matrix.cells[std::size_t{r} * matrix.width + i])) c.oom = true;
                return exhaustive(narrow, kept, budget, nullptr, depth);
            }
        }
        // past this depth, ask for a `_` arm rather than run out of stack
        constexpr int kDeepest = 128;
        if (depth > kDeepest) return undecided = true, false;
        const std::uint32_t width = matrix.width;
        const TypeId of = types[0];
        if (kind(of) == TypeKind::Error || kind(of) == TypeKind::Never) return true;
        Vec<Head> heads(m.allocator);
        Vec<std::uint32_t> wild(m.allocator);
        for (std::uint32_t r = 0; r < matrix.rows; ++r) {
            const std::uint32_t cell = matrix.cells[std::size_t{r} * width];
            if (cell != kNoIndex && !shape(cell).irrefutable) {
                if (!heads.push({shape(cell).head, r})) c.oom = true;
            } else {
                bool all = true;
                for (std::uint32_t i = 1; all && i < width; ++i) {
                    const std::uint32_t other = matrix.cells[std::size_t{r} * width + i];
                    all = other == kNoIndex || shape(other).irrefutable;
                }
                if (all) return true;
                if (!wild.push(r)) c.oom = true;
            }
        }
        const std::uint64_t cost = std::uint64_t{matrix.rows} * width;
        if (cost > budget) return undecided = true, false;
        if (c.oom) return false;
        budget -= cost;
        // what the rows with `_` here cover by themselves; also the answer for a head no row names
        const auto rest = [&](Text* out) {
            Matrix next(m.allocator);
            next.width = width - 1;
            Vec<TypeId> tail(m.allocator);
            for (std::uint32_t i = 1; i < width; ++i)
                if (!tail.push(types[i])) c.oom = true;
            for (std::uint32_t r : wild) {
                if (!next.cells.append(matrix.cells.data() + std::size_t{r} * width + 1, width - 1)) c.oom = true;
                ++next.rows;
            }
            return exhaustive(next, tail, budget, out, depth + 1);
        };
        const std::uint32_t count = constructors(of);
        if (heads.empty() || count == 0) return rest(nullptr) || (note_missing(of, kNoIndex, missing), false);
        std::sort(heads.begin(), heads.end(), [](const Head& x, const Head& y) {
            return x.name < y.name || (x.name == y.name && x.row < y.row);
        });
        int bare = -1;  // the answer of `rest`, computed once
        for (std::uint32_t i = 0; i < count && !c.oom; ++i) {
            const Constructor made = constructor(of, i);
            const Head* from = std::lower_bound(heads.begin(), heads.end(), made.name,
                                                [](const Head& h, std::string_view n) { return h.name < n; });
            const Head* to = from;
            while (to != heads.end() && to->name == made.name) ++to;
            if (from == to) {
                if (bare < 0) bare = rest(nullptr) ? 1 : 0;
                if (bare == 1) continue;
                note_missing(of, i, missing);
                return false;
            }
            Matrix next(m.allocator);
            next.width = made.arity + width - 1;
            const std::uint64_t cells = (static_cast<std::uint64_t>(to - from) + wild.size()) * next.width;
            if (cells > budget) return undecided = true, false;
            Vec<TypeId> column_types(m.allocator);
            for (std::uint32_t a = 0; a < made.arity; ++a)
                if (!column_types.push(made.enum_decl == kNoIndex ? made.only : m.payloads[made.first_payload + a])) c.oom = true;
            for (std::uint32_t a = 1; a < width; ++a)
                if (!column_types.push(types[a])) c.oom = true;
            const auto add = [&](std::uint32_t row, std::uint32_t pattern) {
                std::uint32_t parts = 0;
                if (pattern != kNoIndex) {
                    Children children{tree(), pattern};
                    for (std::uint32_t child; children.next(child);) {
                        if (!is_node(child)) continue;
                        if (parts < made.arity && !next.cells.push(node_of(child))) c.oom = true;
                        ++parts;
                    }
                }
                for (; parts < made.arity; ++parts)
                    if (!next.cells.push(kNoIndex)) c.oom = true;
                if (!next.cells.append(matrix.cells.data() + std::size_t{row} * width + 1, width - 1)) c.oom = true;
                ++next.rows;
            };
            for (const Head* h = from; h != to; ++h) add(h->row, matrix.cells[std::size_t{h->row} * width]);
            for (std::uint32_t r : wild) add(r, kNoIndex);
            if (!exhaustive(next, column_types, budget, nullptr, depth + 1)) {
                note_missing(of, i, missing);
                return false;
            }
        }
        return true;
    }

    void note_missing(TypeId of, std::uint32_t i, Text* missing) {
        if (missing == nullptr) return;
        TextOut o{*missing};
        const TypeKind k = kind(of);
        if (i == kNoIndex) {
            o.put('_');
        } else if (k == TypeKind::Enum) {
            o.put(m.decls[c.type(of).decl].name), o.put("::"), o.put(constructor(of, i).name);
        } else {
            const Constructor made = constructor(of, i);
            o.put(made.name);
            if (made.arity == 1) o.put("(_)");
        }
        if (o.failed) c.oom = true;
    }

    // ---- bodies ----

    void settle_type(TypeId type, std::uint32_t node, int depth) {
        const TypeId root = c.resolve(type);
        const Type x = m.types[root];
        if (depth >= 64 || !c.visit(root)) return;
        if (x.kind != TypeKind::Var) {
            if (x.a != kNoIndex) settle_type(x.a, node, depth + 1);
            if (x.b != kNoIndex) settle_type(x.b, node, depth + 1);
            return;
        }
        if (x.constraint == 1 || x.constraint == 3) m.types[root].a = basic(TypeKind::I32);
        else if (x.constraint == 2) m.types[root].a = basic(TypeKind::F32);
        else {
            if (!body_failed) {
                block_failed = false;
                error("E0208", place(node), {"the type of this cannot be told"}, {}, "give the `let` a type");
            }
            m.types[root].a = bad();
        }
    }

    // Settles what is still a variable and checks integer literals fit.
    void settle() {
        const Tree& t = tree();
        ++c.visit_round;
        for (std::uint32_t node : typed) settle_type(m.files[file]->types[node], node, 0);
        for (std::uint32_t node : typed) {
            if (kind_of(t, node) != Kind::LiteralExpr) continue;
            std::uint32_t token = kNoIndex;
            Children children{t, node};
            for (std::uint32_t child; children.next(child);) token = child;
            if (token == kNoIndex || t.tokens[token].kind != Kind::Int) continue;
            if (symbol(node).extra != 2 && !int_fits(token, kind(m.files[file]->types[node]), symbol(node).extra == 1))
                error("E0210", place(node), {"this number does not fit its type"}, {}, "use a wider type");
        }
    }

    // Whether an integer token, negated or not, is a value of the type.
    bool int_fits(std::uint32_t token, TypeKind k, bool negative) const {
        std::uint64_t value = 0;
        for (char digit : token_name(tree(), token)) {
            const auto d = static_cast<std::uint64_t>(digit - '0');
            if (value > (UINT64_MAX - d) / 10) return false;
            value = value * 10 + d;
        }
        if (negative && (k == TypeKind::U32 || k == TypeKind::U64)) return value == 0;
        const std::uint64_t one = negative ? 1 : 0;
        const std::uint64_t most = k == TypeKind::I32 ? 0x7FFFFFFFull + one : k == TypeKind::U32 ? 0xFFFFFFFFull
                                   : k == TypeKind::I64 ? 0x7FFFFFFFFFFFFFFFull + one : UINT64_MAX;
        return value <= most;
    }

    void reset(std::uint32_t in_file, Context in) {
        file = in_file;
        context = in;
        routine = kNoIndex;
        self_state = kNoIndex;
        result_type = unit();
        leave(0);
        typed.clear();
        pure_state = state_invariant = no_fix = false;
        range_head = kNoIndex;
        block_failed = body_failed = false;
        loop_depth = arm_depth = block_depth = 0;
        sync_floor = -1;
    }

    void routine_body(std::uint32_t index) {
        const std::uint32_t decl = m.routines[index].decl;
        const Decl d = m.decls[decl];
        const Context in = d.kind == DeclKind::Behavior ? Context::Behavior : d.kind == DeclKind::Flow ? Context::Flow
                           : d.kind == DeclKind::System ? Context::System : Context::Fn;
        reset(d.file, in);
        routine = index;
        result_type = d.type;
        m.routines[index].first_local = static_cast<std::uint32_t>(m.locals.size());
        const Tree& t = tree();
        if (in == Context::System && kind(result_type) != TypeKind::Unit) {
            error("E0803", declared_result(), {"a system gives no value"}, {}, "write through a `mut` parameter");
            block_failed = false;
        }
        for (std::uint32_t i = 0; i < d.member_count; ++i) {
            const Member p = m.members[d.first_member + i];
            const Range r = token_range(t, name_token(t, p.node));
            if (find_local(p.name) != kNoIndex) error("E0102", {file, r.start, r.end}, {"`", p.name, "` is declared twice"}, {}, "rename one");
            const std::uint32_t local = declare(p.name, p.type, p.node, r, p.is_mut, true);
            symbol(p.node) = {SymbolKind::Local, local, 0};
            record(p.node, p.type);
            const TypeKind k = kind(p.type);
            if (in == Context::System) {
                const std::uint32_t component_decl = k == TypeKind::Component ? c.type(p.type).decl : kNoIndex;
                if (component_decl == kNoIndex) {
                    if (k != TypeKind::Error) error("E0803", place(p.node), {"the parameters of a system are components"}, {}, "take a component");
                } else {
                    for (std::uint32_t j = 0; j < i; ++j)
                        if (kind(m.members[d.first_member + j].type) == TypeKind::Component &&
                            c.type(m.members[d.first_member + j].type).decl == component_decl)
                            error("E0803", place(p.node), {"a system names each component once"}, {}, "remove one");
                    if (p.is_mut && m.decls[component_decl].readonly)
                        error("E0402", place(p.node), {"`", m.decls[component_decl].name, "` is read-only"}, {}, "remove `mut`",
                              c.name_place(m.decls[component_decl]));
                }
            } else if (p.is_mut && (in == Context::Behavior || in == Context::Flow) && k != TypeKind::State && k != TypeKind::Error) {
                error("E0305", place(p.node), {"a `mut` parameter of a behavior or flow is a `state`"}, {}, "take a state, or return the value");
            }
        }
        const std::uint32_t body = find_child(t, d.node, Kind::Block);
        Children clauses{t, d.node};
        for (std::uint32_t child; clauses.next(child);) {
            if (!is_node(child)) continue;
            const Kind k = kind_of(t, node_of(child));
            if (k != Kind::RequiresClause && k != Kind::EnsuresClause) continue;
            const std::uint32_t condition = node_child(t, node_of(child));
            if (condition == kNoIndex) continue;
            const std::size_t mark = scope.size();
            const Context outer = context;
            context = Context::Contract;
            if (k == Kind::EnsuresClause && kind(result_type) != TypeKind::Unit) {
                const std::uint32_t result = declare("result", result_type, node_of(child), node_range(t, node_of(child)), false, false);
                (void)result;
            }
            require(condition, expression(condition, basic(TypeKind::Bool), true, false), basic(TypeKind::Bool));
            context = outer;
            leave(mark);
        }
        if (body != kNoIndex) {
            const bool value = kind(result_type) != TypeKind::Unit;
            const TypeId got = block(body, value ? result_type : kAny, value);
            if (value && kind(got) != TypeKind::Never) {
                std::uint32_t last = kNoIndex;
                Children all{t, body};
                for (std::uint32_t child; all.next(child);)
                    if (is_node(child)) last = node_of(child);
                const std::uint32_t expr = last != kNoIndex && kind_of(t, last) == Kind::ExprStmt ? node_child(t, last) : kNoIndex;
                block_failed = false;
                if (expr == kNoIndex || kind(got) == TypeKind::Unit)
                    error("E0202", place(expr == kNoIndex ? body : expr), {"the body must end with the value it returns"}, {},
                          "end with a value or `return`", declared_result());
                else
                    require(expr, got, result_type, declared_result());
            }
        }
        settle();
        // a `state` given back is already refused at the signature
        if (!body_failed && body != kNoIndex && kind(result_type) != TypeKind::State) {
            bool done = false;
            placements(body, Kind::Block, false, done);
        }
        if (body_failed && !c.failed_routines.push(index)) c.oom = true;
    }

    // `wait` stands only where rule 10 lets it; a `state` is used in place, never copied.
    // `holder` is the closest ancestor that is not parentheses; `lent`: a state may stand here.
    void placements(std::uint32_t node, Kind holder, bool lent, bool& done) {
        if (done) return;
        const Tree& t = tree();
        const Kind k = kind_of(t, node);
        if (k == Kind::WaitExpr) {
            const bool there = holder == Kind::ExprStmt || holder == Kind::LetStmt || holder == Kind::AssignStmt ||
                               holder == Kind::HoldStmt || holder == Kind::ReturnStmt || holder == Kind::MatchArm || holder == Kind::RaceArm ||
                               holder == Kind::IfExpr || holder == Kind::IfLetExpr || holder == Kind::MatchExpr ||
                               holder == Kind::PathExpr;  // the sole argument of a variant
            if (!there) {
                block_failed = false;
                done = true;
                return error("E0601", place(node), {"`wait` may not stand here"}, {}, "bind it with `let` first");
            }
        }
        if (k == Kind::NameExpr && !lent && kind(m.files[file]->types[node]) == TypeKind::State &&
            symbol(node).kind == SymbolKind::Local) {
            block_failed = false;
            done = true;
            return error("E0501", place(node), {"a `state` is never copied"}, {}, "use its fields, or pass it to a call");
        }
        const Symbol s = symbol(node);
        const bool call = k == Kind::CallExpr;
        const bool routine_call = call && s.kind == SymbolKind::Decl;
        const bool variant = call && (s.kind == SymbolKind::Variant ||
                                      (s.kind == SymbolKind::Builtin && (s.index == static_cast<std::uint32_t>(Builtin::Some) ||
                                                                         s.index == static_cast<std::uint32_t>(Builtin::Ok) ||
                                                                         s.index == static_cast<std::uint32_t>(Builtin::Err))));
        const Kind mine = k == Kind::ParenExpr ? holder : k;
        std::uint32_t at = 0;
        for (std::uint32_t child : t.children_of(node)) {
            if (!is_node(child)) continue;
            const std::uint32_t inner = node_of(child);
            const Kind inner_kind = kind_of(t, inner);
            if (inner_kind == Kind::ArgList) {
                std::uint32_t arguments_count = 0;
                for (std::uint32_t a : t.children_of(inner)) arguments_count += is_node(a) ? 1u : 0u;
                for (std::uint32_t a : t.children_of(inner))
                    if (is_node(a))
                        placements(node_of(a), variant && arguments_count == 1 ? Kind::PathExpr : Kind::ArgList, routine_call, done);
                continue;
            }
            bool may = false;
            if (k == Kind::FieldExpr) may = true;
            else if (k == Kind::ParenExpr || k == Kind::MutArg) may = lent;
            // the condition of `if` and the subject of `match` are first; their blocks and arms hold statements
            Kind above = mine;
            if (k == Kind::IfExpr && at > 0) above = Kind::Block;
            placements(inner, above, may, done);
            ++at;
        }
    }

    // How a number of this type is held: `u64` and the other integers exactly, `Duration` and `Time` as whole
    // nanoseconds, `f32` and `Angle` rounded as they will be stored.
    enum class Numeric { Whole, Unsigned, Single, Double };

    Numeric numeric_of(TypeId type) const {
        const TypeKind k = kind(type);
        if (k == TypeKind::U64) return Numeric::Unsigned;
        if (c.is_integer(type) || k == TypeKind::Duration || k == TypeKind::Time) return Numeric::Whole;
        return k == TypeKind::F32 || k == TypeKind::Angle ? Numeric::Single : Numeric::Double;
    }
    static double rounded(double v, Numeric as) { return as == Numeric::Single ? static_cast<double>(static_cast<float>(v)) : v; }

    // False when the result does not fit the type, so the script would trap.
    bool within(std::int64_t v, TypeId type) const {
        switch (kind(type)) {
            case TypeKind::I32: return v >= INT32_MIN && v <= INT32_MAX;
            case TypeKind::U32: return v >= 0 && v <= UINT32_MAX;
            default: return true;
        }
    }

    static bool apply_unsigned(std::string_view op, std::int64_t& out, std::int64_t right) {
        const auto a = static_cast<std::uint64_t>(out), b = static_cast<std::uint64_t>(right);
        std::uint64_t r = 0;
        if (op == "+" && a <= UINT64_MAX - b) r = a + b;
        else if (op == "-" && a >= b) r = a - b;
        else if (op == "*" && (a == 0 || b <= UINT64_MAX / a)) r = a * b;
        else if (op == "/" && b != 0) r = a / b;
        else if (op == "%" && b != 0) r = a % b;
        else return false;
        out = static_cast<std::int64_t>(r);
        return true;
    }

    static bool apply(std::string_view op, std::int64_t a, std::int64_t b, std::int64_t& out) {
        constexpr std::int64_t kLow = INT64_MIN, kHigh = INT64_MAX;
        if (op == "+") {
            if (b > 0 ? a > kHigh - b : a < kLow - b) return false;
            out = a + b;
        } else if (op == "-") {
            if (b < 0 ? a > kHigh + b : a < kLow + b) return false;
            out = a - b;
        } else if (op == "*") {
            if (a != 0 && b != 0 &&
                ((a == -1 && b == kLow) || (b == -1 && a == kLow) || (a > 0 ? (b > 0 ? a > kHigh / b : b < kLow / a)
                                                                             : (b > 0 ? a < kLow / b : b < kHigh / a))))
                return false;
            out = a * b;
        } else if (op == "/" || op == "%") {
            if (b == 0 || (a == kLow && b == -1)) return false;
            out = op == "/" ? a / b : a % b;
        } else {
            return false;
        }
        return true;
    }

    // The number a constant expression stands for: literals, `ZERO`, other constants, parentheses, `-` and
    // `+ - * / %`. False when it cannot be told.
    bool number_of(std::uint32_t of_file, std::uint32_t node, TypeId type, Value& out, int depth = 0) {
        constexpr int kDeepest = 256;  // the parser nests expressions less deeply than this
        const Tree& t = m.files[of_file]->tree;
        const Numeric as = numeric_of(type);
        if (depth > kDeepest) return false;
        const Kind k = kind_of(t, node);
        if (k == Kind::ParenExpr) {
            const std::uint32_t inner = node_child(t, node);
            return inner != kNoIndex && number_of(of_file, inner, type, out, depth + 1);
        }
        if (k == Kind::UnaryExpr) {
            const std::uint32_t inner = node_child(t, node);
            if (inner == kNoIndex || find_token(t, node, "-") == kNoIndex) return false;
            // the lowest integer has no positive counterpart
            if (as == Numeric::Whole && kind_of(t, inner) == Kind::LiteralExpr) return literal(t, inner, type, true, out);
            if (!number_of(of_file, inner, type, out, depth + 1)) return false;
            if (as == Numeric::Unsigned) return out.whole == 0;
            if (out.whole == INT64_MIN) return false;
            out = {-out.real, -out.whole};
            return as != Numeric::Whole || within(out.whole, type);
        }
        if (k == Kind::NameExpr) {
            const std::uint32_t decl = c.find_decl(name_of(t, node), of_file);
            if (decl < broken.size() && broken[decl] != 0) met_broken = true;
            if (decl >= worked_out.size() || !worked_out[decl].known) return false;
            out = worked_out[decl].value;
            return true;
        }
        if (k == Kind::PathExpr) {
            std::string_view words[2];
            int count = 0;
            Children parts{t, node};
            for (std::uint32_t child; parts.next(child);)
                if (!is_node(child) && token_name(t, child) != "::" && count < 2) words[count++] = token_name(t, child);
            out = {};
            return count == 2 && (words[0] == "Duration" || words[0] == "Time") && words[1] == "ZERO";
        }
        if (k == Kind::BinaryExpr) {
            std::string_view op;
            bool first = true;
            Children parts{t, node};  // without the trivia between them
            for (std::uint32_t child; parts.next(child);) {
                if (!is_node(child)) {
                    op = token_name(t, child);
                    continue;
                }
                Value right;
                if (!number_of(of_file, node_of(child), type, first ? out : right, depth + 1)) return false;
                if (first) {
                    first = false;
                    continue;
                }
                if (as == Numeric::Unsigned) {
                    if (!apply_unsigned(op, out.whole, right.whole)) return false;
                    continue;
                }
                if (as == Numeric::Whole) {
                    if (!apply(op, out.whole, right.whole, out.whole) || !within(out.whole, type)) return false;
                    continue;
                }
                if ((op == "/" || op == "%") && right.real == 0) return false;
                if (op == "+") out.real += right.real;
                else if (op == "-") out.real -= right.real;
                else if (op == "*") out.real *= right.real;
                else if (op == "/") out.real /= right.real;
                else if (op == "%") out.real = std::fmod(out.real, right.real);
                else return false;
                out.real = rounded(out.real, as);
            }
            return !first;
        }
        return k == Kind::LiteralExpr && literal(t, node, type, false, out);
    }

    bool literal(const Tree& t, std::uint32_t node, TypeId type, bool negative, Value& out) const {
        std::uint32_t token = kNoIndex;
        Children children{t, node};
        for (std::uint32_t child; children.next(child);) token = child;
        if (token == kNoIndex) return false;
        const std::string_view text = token_name(t, token);
        std::size_t digits = 0;
        while (digits < text.size() && ((text[digits] >= '0' && text[digits] <= '9') || text[digits] == '.')) ++digits;
        if (digits == 0) return false;
        const std::string_view number = text.substr(0, digits), suffix = text.substr(digits);
        out = {};
        if (kind(type) == TypeKind::Duration) return duration(number, suffix, negative, out.whole);
        const Numeric as = numeric_of(type);
        if (as == Numeric::Whole || as == Numeric::Unsigned) {
            std::uint64_t n = 0;
            const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), n);
            if (error != std::errc() || end != number.data() + number.size() || !suffix.empty()) return false;
            if (as == Numeric::Unsigned) {
                out.whole = static_cast<std::int64_t>(n);
                return !negative || n == 0;
            }
            if (n > static_cast<std::uint64_t>(INT64_MAX) + (negative ? 1 : 0)) return false;
            out.whole = static_cast<std::int64_t>(negative ? 0 - n : n);
            return within(out.whole, type);
        }
        // rounded once, straight to the type that will hold it
        std::errc error{};
        if (as == Numeric::Single) {
            float value = 0;
            error = std::from_chars(number.data(), number.data() + number.size(), value).ec;
            out.real = static_cast<double>(value);
        } else {
            error = std::from_chars(number.data(), number.data() + number.size(), out.real).ec;
        }
        if (negative) out.real = -out.real;
        return error == std::errc();
    }

    // `1.005s` is exactly 1005000000 ns; what lies below a nanosecond is dropped.
    static bool duration(std::string_view number, std::string_view suffix, bool negative, std::int64_t& out) {
        const std::int64_t unit = suffix == "ms" ? 1'000'000 : suffix == "s" ? 1'000'000'000 : suffix == "min" ? 60'000'000'000 : 0;
        if (unit == 0) return false;
        std::int64_t whole = 0, part = 0, scale = unit;
        std::size_t i = 0;
        for (; i < number.size() && number[i] != '.'; ++i) {
            const std::int64_t digit = number[i] - '0';
            if (whole > (INT64_MAX / unit - digit) / 10) return false;
            whole = whole * 10 + digit;
        }
        for (++i; i < number.size(); ++i) {
            if (number[i] == '.') return false;
            scale /= 10;
            part += (number[i] - '0') * scale;
        }
        if (whole * unit > INT64_MAX - part) return false;
        out = whole * unit + part;
        if (negative) out = -out;
        return true;
    }

    // Every constant after the ones it names (`order`), then each `@range` against them.
    void check_ranges() {
        if (ranges.empty()) return;
        for (std::size_t i = 0; i < m.decls.size() && !c.oom; ++i)
            if (!worked_out.push({})) c.oom = true;
        for (std::uint32_t decl : order) {
            if (c.oom) return;
            const Decl d = m.decls[decl];
            const Tree& t = m.files[d.file]->tree;
            std::uint32_t value = kNoIndex;
            Children children{t, d.node};
            for (std::uint32_t child; children.next(child);) {
                if (!is_node(child)) continue;
                const Kind k = kind_of(t, node_of(child));
                if (k != Kind::Type && k != Kind::Annotation) value = node_of(child);
            }
            Value found;
            met_broken = false;
            if (value != kNoIndex && number_of(d.file, value, d.type, found)) worked_out[decl] = {found, true};
            if (met_broken) broken[decl] = 1;
        }
        for (const Range_& r : ranges) {
            if (c.oom) return;
            const Place at = c.place(r.file, r.annotation);
            const TypeKind k = kind(r.type);
            if (!c.is_numeric(r.type) && k != TypeKind::Duration && k != TypeKind::Angle && k != TypeKind::Time) {
                c.report("E0706", at, {"`@range` is for numbers and durations"}, {}, "remove it");
                continue;
            }
            Value lo, hi, x;
            met_broken = false;
            const bool told = number_of(r.file, r.lo, r.type, lo) && number_of(r.file, r.hi, r.type, hi) &&
                              number_of(r.file, r.value, r.type, x);
            if (met_broken) continue;  // its cause is already reported
            if (!told) {
                c.report("E0708", at, {"`@range` needs a value the checker can work out"}, {},
                         "use literals, constants and `+ - * / %`");
                continue;
            }
            const auto outside = [](auto low, auto high, auto v) { return low > high || v < low || v > high; };
            const Numeric as = numeric_of(r.type);
            const auto u = [](std::int64_t v) { return static_cast<std::uint64_t>(v); };
            if (as == Numeric::Whole ? outside(lo.whole, hi.whole, x.whole)
                : as == Numeric::Unsigned ? outside(u(lo.whole), u(hi.whole), u(x.whole))
                                          : outside(lo.real, hi.real, x.real))
                c.report("E0706", at, {"the value must lie in `@range(lo, hi)`"}, {}, "widen the range or change the value");
        }
    }

    void range(std::uint32_t let_node, std::uint32_t value, TypeId type) {
        const Tree& t = tree();
        Children children{t, let_node};
        for (std::uint32_t child; children.next(child);) {
            if (!is_node(child) || kind_of(t, node_of(child)) != Kind::Annotation) continue;
            const std::uint32_t annotation = node_of(child);
            if (name_of(t, annotation) != "range") continue;
            const std::uint32_t lo = node_child(t, annotation, 0), hi = node_child(t, annotation, 1);
            if (lo == kNoIndex || hi == kNoIndex) continue;
            require(lo, expression(lo, type, true, false), type);
            require(hi, expression(hi, type, true, false), type);
            // judged once every constant has been checked
            if (!body_failed && !ranges.push({file, annotation, lo, hi, value, type})) c.oom = true;
        }
    }

    void constant(std::uint32_t index) {
        const Decl d = m.decls[index];
        reset(d.file, Context::Constant);
        const Tree& t = tree();
        std::uint32_t value = kNoIndex;
        const std::uint32_t type_node = find_child(t, d.node, Kind::Type);
        Children children{t, d.node};
        for (std::uint32_t child; children.next(child);)
            if (is_node(child) && node_of(child) != type_node && kind_of(t, node_of(child)) != Kind::Annotation)
                value = node_of(child);
        if (value == kNoIndex) return;
        const TypeId got = expression(value, type_node != kNoIndex ? d.type : kAny, true, false);
        require(value, got, d.type);
        range(d.node, value, d.type);
        settle();
        if (body_failed && index < broken.size()) broken[index] = 1;
    }

    void constant_uses(std::uint32_t of_file, std::uint32_t node, Vec<std::uint32_t>& uses_) {
        const Tree& t = m.files[of_file]->tree;
        if (kind_of(t, node) == Kind::NameExpr) {
            const std::uint32_t decl = c.find_decl(name_of(t, node), of_file);
            if (decl != kNoIndex && m.decls[decl].kind == DeclKind::Const && !uses_.push(decl)) c.oom = true;
        }
        for (std::uint32_t child : t.children_of(node))
            if (is_node(child)) constant_uses(of_file, node_of(child), uses_);
    }

    // Depth first over what each top-level `let` names, with an explicit stack.
    void constant_cycles() {
        Vec<std::uint32_t> uses_(m.allocator), begin(m.allocator), end(m.allocator), work(m.allocator);
        Vec<std::uint8_t> state(m.allocator);
        for (std::uint32_t i = 0; i < m.decls.size() && !c.oom; ++i)
            if (!broken.push(0)) c.oom = true;
        for (std::uint32_t i = 0; i < m.decls.size() && !c.oom; ++i) {
            const Decl& d = m.decls[i];
            if (!begin.push(static_cast<std::uint32_t>(uses_.size()))) c.oom = true;
            if (d.kind == DeclKind::Const) constant_uses(d.file, d.node, uses_);
            if (!end.push(static_cast<std::uint32_t>(uses_.size())) || !state.push(0)) c.oom = true;
        }
        for (std::uint32_t root = 0; root < m.decls.size() && !c.oom; ++root) {
            if (state[root] != 0) continue;
            state[root] = 1;
            if (!work.push(root)) c.oom = true;
            while (!work.empty() && !c.oom) {
                const std::uint32_t v = work.back();
                if (begin[v] == end[v]) {
                    state[v] = 2;
                    if (m.decls[v].kind == DeclKind::Const && !order.push(v)) c.oom = true;
                    work.pop();
                    continue;
                }
                const std::uint32_t to = uses_[begin[v]++];
                if (state[to] == 1) {
                    c.report("E0106", c.name_place(m.decls[v]), {"`", m.decls[to].name, "` is defined through itself"}, {},
                             "give one of them a value of its own", c.name_place(m.decls[to]));
                    begin[v] = end[v];  // one report per constant
                    broken[v] = 1;
                } else if (state[to] == 0) {
                    state[to] = 1;
                    if (!work.push(to)) c.oom = true;
                }
            }
        }
    }

    // `invariant` of a state, `requires` of an asset: fields are bare names.
    void conditions(std::uint32_t index) {
        const Decl d = m.decls[index];
        reset(d.file, Context::Contract);
        self_state = index;
        pure_state = true;
        state_invariant = m.decls[index].kind == DeclKind::State;
        const Tree& t = tree();
        const auto one = [&](std::uint32_t holder) {
            const std::uint32_t condition = node_child(t, holder);
            if (condition == kNoIndex) return;
            block_failed = false;
            require(condition, expression(condition, basic(TypeKind::Bool), true, false), basic(TypeKind::Bool));
        };
        const std::uint32_t members = find_child(t, d.node, Kind::MemberList);
        if (members != kNoIndex) {
            Children entries{t, members};
            for (std::uint32_t child; entries.next(child);)
                if (is_node(child) && kind_of(t, node_of(child)) == Kind::InvariantDecl) one(node_of(child));
        }
        Children clauses{t, d.node};
        for (std::uint32_t child; clauses.next(child);)
            if (is_node(child) && kind_of(t, node_of(child)) == Kind::RequiresClause) one(node_of(child));
        // defaults are constants
        pure_state = state_invariant = false;
        context = Context::Constant;
        self_state = kNoIndex;
        for (std::uint32_t i = 0; i < d.member_count; ++i) {
            const Member field_ = m.members[d.first_member + i];
            if (!field_.has_default) continue;
            const std::uint32_t type_node = find_child(t, field_.node, Kind::Type);
            std::uint32_t value = kNoIndex;
            Children parts{t, field_.node};
            for (std::uint32_t child; parts.next(child);)
                if (is_node(child) && node_of(child) != type_node && kind_of(t, node_of(child)) != Kind::Annotation)
                    value = node_of(child);
            if (value == kNoIndex) continue;
            block_failed = false;
            require(value, expression(value, field_.type, true, false), field_.type);
        }
        settle();
    }
};

}  // namespace

void Checker::check_bodies() {
    Body body(*this);
    body.constant_cycles();
    // constants first: bodies read their types
    for (std::uint32_t i = 0; i < m.decls.size() && !oom; ++i)
        if (m.decls[i].kind == DeclKind::Const) body.constant(i);
    body.check_ranges();
    for (std::uint32_t i = 0; i < m.decls.size() && !oom; ++i) {
        const DeclKind k = m.decls[i].kind;
        if (k == DeclKind::State || k == DeclKind::Struct || k == DeclKind::Asset || k == DeclKind::Component) body.conditions(i);
    }
    for (std::uint32_t i = 0; i < m.routines.size() && !oom; ++i)
        if (!m.decls[m.routines[i].decl].header) body.routine_body(i);
}

}  // namespace stone::checking
