// Types every expression and checks the rules that are local to one place: rules 2, 3, 6, 7, 9 (parts), 10, 11,
// 13, 16 to 18, 21 and B9.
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

    explicit Body(Checker& checker) : c(checker), m(checker.m), scope(checker.m.allocator), typed(checker.m.allocator) {}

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
        const bool literal = kind_of(tree(), node) == Kind::LiteralExpr && c.type(got).kind == TypeKind::Var &&
                             c.type(got).constraint == 1;
        if (literal && c.is_float(want)) {
            out.put(source(node)), out.put(".0");
            fix = {r.start, r.end, view(replacement), "certain"};
        } else if (c.is_numeric(got) && c.is_numeric(want) && c.type(want).kind != TypeKind::Var) {
            out.put(view(b)), out.put('('), out.put(source(node)), out.put(')');
            fix = {r.start, r.end, view(replacement), "certain"};
        } else if (kind(want) == TypeKind::Option && c.type(want).a != kNoIndex && kind(got) == kind(c.type(want).a)) {
            out.put("Some("), out.put(source(node)), out.put(')');
            fix = {r.start, r.end, view(replacement), "likely"};
        }
        if (out.failed) c.oom = true;
        error("E0202", place(node), {"expected `", view(b), "`, found `", view(a), "`"}, fix,
              fix.confidence ? nullptr : "give a value of the expected type", declared);
        return false;
    }

    // ---- names ----

    std::uint32_t find_local(std::string_view name) const {
        for (std::size_t i = scope.size(); i > 0; --i)
            if (m.locals[scope[i - 1]].name == name) return scope[i - 1];
        return kNoIndex;
    }

    std::uint32_t declare(std::string_view name, TypeId type, std::uint32_t node, Range r, bool is_mut, bool is_param) {
        Local local{};
        local.name = name, local.type = type, local.file = file, local.node = node;
        local.start = r.start, local.end = r.end;
        local.is_mut = is_mut, local.is_param = is_param;
        local.is_state = kind(type) == TypeKind::State;
        const auto index = static_cast<std::uint32_t>(m.locals.size());
        if (!m.locals.push(local) || !scope.push(index)) c.oom = true;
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
        for (std::uint32_t l : scope) consider(m.locals[l].name);
        for (const Decl& d : m.decls)
            if (d.shared || d.file == file) consider(d.name);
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
        for (const CheckDiagnostic& other : m.diagnostics)  // one missing section is one cause
            if (other.file == file && other.code == std::string_view("E0103")) {
                body_failed = true;
                return;
            }
        Text added(m.allocator);
        TextOut out{added};
        Fix fix;
        const Tree& t = tree();
        const std::uint32_t use = find_child(t, t.root, Kind::UseItem);
        if (use != kNoIndex) {
            const Range u = node_range(t, use);
            out.put(", "), out.put(d.section);
            fix = {u.end, u.end, view(added), "certain"};
        } else {
            out.put("use "), out.put(d.section), out.put('\n');
            fix = {0, 0, view(added), "certain"};
        }
        if (out.failed) c.oom = true;
        error("E0103", {file, r.start, r.end}, {"`", name, "` needs `use ", d.section, "`"}, fix, nullptr, c.name_place(d));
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
        scope.truncate(mark);
        return record(node, never ? basic(TypeKind::Never) : result);
    }

    // What an unused value may not be: a `Result`, or what `push` answers.
    void discard(std::uint32_t node, TypeId got, bool in_arm) {
        const Kind k = kind_of(tree(), node);
        if (k == Kind::IfExpr || k == Kind::IfLetExpr || k == Kind::MatchExpr || k == Kind::Block || k == Kind::RaceExpr) return;
        const Symbol s = symbol(node);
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
            const TypeId result = arithmetic(node, op.substr(0, 1), to, from);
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
        scope.truncate(mark);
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

    // The variant `Enum::name` names, or kNoIndex after reporting.
    std::uint32_t variant_of(std::uint32_t node, std::uint32_t& enum_decl) {
        const Tree& t = tree();
        std::uint32_t first = kNoIndex, second = kNoIndex;
        path_parts(node, first, second);
        if (first == kNoIndex || second == kNoIndex) return kNoIndex;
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
        const TypeKind k = kind(got);
        const bool ok = c.is_float(got) || k == TypeKind::I32 || k == TypeKind::I64 || k == TypeKind::Vec2 || k == TypeKind::Vec3 ||
                        k == TypeKind::Angle || k == TypeKind::Duration || k == TypeKind::Error ||
                        (k == TypeKind::Var && c.type(got).constraint == 1);
        if (!ok) error("E0207", place(node), {"this cannot be negated"}, {}, "only signed numbers, vectors, angles and durations");
        return record(node, got);
    }

    // The result of `l op r` for `+ - * / %`.
    TypeId arithmetic(std::uint32_t node, std::string_view op, TypeId l, TypeId r) {
        const TypeKind a = kind(l), b = kind(r);
        const TypeKind add_like = TypeKind::Error;
        if (a == add_like || b == add_like) return bad();
        const bool sum = op == "+" || op == "-";
        const bool vector_a = a == TypeKind::Vec2 || a == TypeKind::Vec3, vector_b = b == TypeKind::Vec2 || b == TypeKind::Vec3;
        if (vector_a || vector_b) {
            if (sum && a == b) return l;
            if ((op == "*" || op == "/") && vector_a && c.is_float(r) && c.unify(r, basic(TypeKind::F32))) return l;
            if (op == "*" && vector_b && c.is_float(l)) {
                error("E0207", place(node), {"write the vector first: `v * f32`"}, {}, "swap the two sides");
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

    bool comparable(TypeId t, int depth = 0) const {
        const TypeKind k = kind(t);
        if (k == TypeKind::List || k == TypeKind::State || k == TypeKind::Range || k == TypeKind::Asset) return depth == 0 && k == TypeKind::Asset;
        return true;
    }

    TypeId binary(std::uint32_t node) {
        const Tree& t = tree();
        TypeId left = bad();
        std::uint32_t left_node = kNoIndex;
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
                const TypeId right = expression(operand, left, true, false);
                const bool text = (kind(left) == TypeKind::Str || kind(left) == TypeKind::FixedStr) &&
                                  (kind(right) == TypeKind::Str || kind(right) == TypeKind::FixedStr);
                if (!text && (!c.unify(left, right) || !comparable(left))) require(operand, right, left);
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
                const TypeId right = expression(operand, left, true, false);
                if (!(c.is_integer(left) || kind(left) == TypeKind::Error)) require(left_node, left, basic(TypeKind::I32));
                require(operand, right, left);
                left = c.intern(TypeKind::Range, left);
            } else {
                const TypeId right = expression(operand, c.is_numeric(left) ? left : kAny, true, false);
                left = arithmetic(node, op, left, right);
            }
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
        if (context == Context::Flow && d.kind == DeclKind::Behavior)
            error("E0403", place(node), {"a flow cannot call a behavior"}, {}, "call it from a behavior", c.name_place(d));
        TypeId result = d.type;
        if (count(node, args, d.member_count, c.name_place(d))) {
            for (std::uint32_t i = 0; i < d.member_count; ++i) parameter(args.nodes[i], d, i, result);
            overlapping(args, d);
        }
        return result;
    }

    void parameter(std::uint32_t node, const Decl& d, std::uint32_t i, TypeId& result) {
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
                return;
            }
            symbol(node) = {SymbolKind::Decl, found, 0};
            record(node, m.decls[found].type);
            if (kind(d.type) == TypeKind::Enum && c.type(d.type).decl == kNoIndex) result = m.decls[found].type;
            return;
        }
        const bool marked = kind_of(t, node) == Kind::MutArg;
        const std::uint32_t value = marked ? node_child(t, node) : node;
        if (value == kNoIndex) return;
        const TypeId got = expression(value, p.type, true, false);
        if (marked) record(node, got);
        require(value, got, p.type, declared);
        const Range r = node_range(t, node);
        if (p.is_mut && !marked) {
            Text replacement(m.allocator);
            TextOut out{replacement};
            out.put("mut "), out.put(source(node));
            if (out.failed) c.oom = true;
            error("E0302", place(node), {"`", p.name, "` is `mut`: write `mut` at the call"},
                  {r.start, r.end, view(replacement), "certain"}, nullptr, declared);
        } else if (!p.is_mut && marked) {
            error("E0302", place(node), {"`", p.name, "` is not `mut`"}, {r.start, r.end, source(value), "certain"}, nullptr, declared);
        } else if (marked && writable(value)) {
            // across a call that waits, only a whole state may be lent out
            const bool waits = d.kind != DeclKind::Fn && d.kind != DeclKind::Command;
            PathKey path;
            const bool whole_state = path_of(value, path) && path.local != kNoIndex && path.depth == 0 &&
                                     kind_of(t, value) == Kind::NameExpr && m.locals[path.local].is_state;
            // a script whose own `mut` parameter is no state is already refused where it is declared
            const bool refused_there = (d.kind == DeclKind::Behavior || d.kind == DeclKind::Flow) && kind(p.type) != TypeKind::State;
            if (waits && !whole_state && !refused_there)
                error("E0503", place(value), {"only a whole `state` may be passed as `mut` to a call that waits"}, {},
                      "pass the state and change the field inside");
        }
    }

    void overlapping(const Args& args, const Decl& d) {
        const Tree& t = tree();
        for (std::size_t i = 0; i < args.nodes.size() && i < d.member_count; ++i) {
            if (kind_of(t, args.nodes[i]) != Kind::MutArg) continue;
            PathKey lent;
            if (!path_of(node_child(t, args.nodes[i]), lent)) continue;
            for (std::size_t j = 0; j < args.nodes.size(); ++j) {
                if (i == j) continue;
                const std::uint32_t other = kind_of(t, args.nodes[j]) == Kind::MutArg ? node_child(t, args.nodes[j]) : args.nodes[j];
                PathKey used;
                if (other != kNoIndex && path_of(other, used) && overlaps(lent, used))
                    error("E0303", place(args.nodes[j]), {"a `mut` argument may not overlap another"}, {}, "pass a copy",
                          place(args.nodes[i]));
            }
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
        scope.truncate(mark);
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
            scope.truncate(mark);
        }
        if (kind(of) != TypeKind::Error && !block_failed && !exhaustive(patterns, of, 0)) {
            Text missing(m.allocator);
            missing_case(patterns, of, missing);
            error("E0205", place(subject == kNoIndex ? node : subject), {"missing case: `", view(missing), "`"}, {},
                  "add the arm, or `_`");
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
            scope.truncate(mark);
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
            if (decl != kNoIndex && m.decls[decl].kind >= DeclKind::Fn && m.decls[decl].kind != DeclKind::System)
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
                if (c.find_member(d, head) != kNoIndex) {
                    Text replacement(m.allocator);
                    TextOut out{replacement};
                    out.put(d.name), out.put("::"), out.put(head);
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

    // The patterns in the `position` slot of those rows that name `head`.
    bool column(const Vec<std::uint32_t>& rows, std::string_view head, TypeId of, int depth) const {
        Vec<std::uint32_t> below(m.allocator);
        for (std::uint32_t row : rows) {
            const Shape s = shape(row);
            if (s.head != head || s.irrefutable) continue;
            if (s.part_count == 0) return true;
            if (s.part_count == 1) {
                if (!below.push(s.parts[0])) return true;
                continue;
            }
            bool all = s.part_count <= 4;
            for (std::uint32_t i = 0; all && i < s.part_count; ++i) all = shape(s.parts[i]).irrefutable;
            if (all) return true;
        }
        return !below.empty() && exhaustive(below, of, depth + 1);
    }

    bool exhaustive(const Vec<std::uint32_t>& rows, TypeId of, int depth) const {
        for (std::uint32_t row : rows)
            if (shape(row).irrefutable) return true;
        if (depth > 16) return false;
        switch (kind(of)) {
            case TypeKind::Error: case TypeKind::Never: return true;
            case TypeKind::Bool: {
                bool yes = false, no = false;
                for (std::uint32_t row : rows) yes = yes || shape(row).head == "true", no = no || shape(row).head == "false";
                return yes && no;
            }
            case TypeKind::Option: return column(rows, "None", of, depth) && column(rows, "Some", c.type(of).a, depth);
            case TypeKind::Result: return column(rows, "Ok", c.type(of).a, depth) && column(rows, "Err", c.type(of).b, depth);
            case TypeKind::Enum: {
                if (c.type(of).decl == kNoIndex) return false;
                const Decl& d = m.decls[c.type(of).decl];
                for (std::uint32_t i = 0; i < d.member_count; ++i) {
                    const Member& v = m.members[d.first_member + i];
                    const TypeId inner = v.payload_count == 1 ? m.payloads[v.first_payload] : bad();
                    if (!column(rows, v.name, inner, depth)) return false;
                }
                return d.member_count > 0;
            }
            default: return false;
        }
    }

    void missing_case(const Vec<std::uint32_t>& rows, TypeId of, Text& out) const {
        TextOut o{out};
        const TypeKind k = kind(of);
        if (k == TypeKind::Bool) {
            bool yes = false;
            for (std::uint32_t row : rows) yes = yes || shape(row).head == "true";
            o.put(yes ? "false" : "true");
        } else if (k == TypeKind::Option) {
            o.put(column(rows, "None", of, 0) ? "Some(_)" : "None");
        } else if (k == TypeKind::Result) {
            o.put(column(rows, "Ok", c.type(of).a, 0) ? "Err(_)" : "Ok(_)");
        } else if (k == TypeKind::Enum && c.type(of).decl != kNoIndex) {
            const Decl& d = m.decls[c.type(of).decl];
            for (std::uint32_t i = 0; i < d.member_count; ++i) {
                const Member& v = m.members[d.first_member + i];
                const TypeId inner = v.payload_count == 1 ? m.payloads[v.first_payload] : bad();
                if (column(rows, v.name, inner, 0)) continue;
                o.put(d.name), o.put("::"), o.put(v.name);
                return;
            }
        } else {
            o.put('_');
        }
    }

    // ---- bodies ----

    void settle_type(TypeId type, std::uint32_t node, int depth) {
        const TypeId root = c.resolve(type);
        const Type x = m.types[root];
        if (x.kind != TypeKind::Var) {
            if (depth < 16 && x.a != kNoIndex) settle_type(x.a, node, depth + 1);
            if (depth < 16 && x.b != kNoIndex) settle_type(x.b, node, depth + 1);
            return;
        }
        if (x.constraint == 1) m.types[root].a = basic(TypeKind::I32);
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
        for (std::uint32_t node : typed) settle_type(m.files[file]->types[node], node, 0);
        for (std::uint32_t node : typed) {
            if (kind_of(t, node) != Kind::LiteralExpr) continue;
            std::uint32_t token = kNoIndex;
            Children children{t, node};
            for (std::uint32_t child; children.next(child);) token = child;
            if (token == kNoIndex || t.tokens[token].kind != Kind::Int) continue;
            std::uint64_t value = 0;
            bool too_big = false;
            for (char digit : token_name(t, token)) {
                const auto d = static_cast<std::uint64_t>(digit - '0');
                if (value > (UINT64_MAX - d) / 10) too_big = true;
                else value = value * 10 + d;
            }
            const TypeKind k = kind(m.files[file]->types[node]);
            const std::uint64_t most = k == TypeKind::I32 ? 0x80000000ull : k == TypeKind::U32 ? 0xFFFFFFFFull
                                       : k == TypeKind::I64 ? 0x8000000000000000ull : UINT64_MAX;
            if (too_big || value > most) error("E0210", place(node), {"this number does not fit its type"}, {}, "use a wider type");
        }
    }

    void reset(std::uint32_t in_file, Context in) {
        file = in_file;
        context = in;
        routine = kNoIndex;
        self_state = kNoIndex;
        result_type = unit();
        scope.clear();
        typed.clear();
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
        std::uint64_t seen_components = 0;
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
        (void)seen_components;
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
            scope.truncate(mark);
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
        if (body_failed && !c.failed_routines.push(index)) c.oom = true;
    }

    // `@range(lo, hi)` on a numeric or duration `let`, with the value inside.
    bool number_of(std::uint32_t node, double& out) const {
        const Tree& t = tree();
        if (kind_of(t, node) == Kind::UnaryExpr) {
            const std::uint32_t inner = node_child(t, node);
            if (inner == kNoIndex || !number_of(inner, out)) return false;
            out = -out;
            return true;
        }
        if (kind_of(t, node) != Kind::LiteralExpr) return false;
        std::uint32_t token = kNoIndex;
        Children children{t, node};
        for (std::uint32_t child; children.next(child);) token = child;
        if (token == kNoIndex) return false;
        const std::string_view text = token_name(t, token);
        double value = 0, scale = 1;
        std::size_t i = 0;
        bool fraction = false;
        for (; i < text.size() && ((text[i] >= '0' && text[i] <= '9') || text[i] == '.'); ++i) {
            if (text[i] == '.') fraction = true;
            else {
                value = value * 10 + (text[i] - '0');
                if (fraction) scale *= 10;
            }
        }
        value /= scale;
        const std::string_view suffix = text.substr(i);
        if (suffix == "s") value *= 1000;
        else if (suffix == "min") value *= 60000;
        out = value;
        return i > 0;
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
            double a = 0, b = 0, x = 0;
            const bool numbers = number_of(lo, a) && number_of(hi, b);
            if (!numbers || a > b || (number_of(value, x) && (x < a || x > b)))
                error("E0706", place(annotation), {"the value must lie in `@range(lo, hi)`"}, {}, "widen the range or change the value");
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
    }

    // `invariant` of a state, `requires` of an asset: fields are bare names.
    void conditions(std::uint32_t index) {
        const Decl d = m.decls[index];
        reset(d.file, Context::Contract);
        self_state = index;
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
    // constants first: bodies read their types
    for (std::uint32_t i = 0; i < m.decls.size() && !oom; ++i)
        if (m.decls[i].kind == DeclKind::Const) body.constant(i);
    for (std::uint32_t i = 0; i < m.decls.size() && !oom; ++i) {
        const DeclKind k = m.decls[i].kind;
        if (k == DeclKind::State || k == DeclKind::Struct || k == DeclKind::Asset || k == DeclKind::Component) body.conditions(i);
    }
    for (std::uint32_t i = 0; i < m.routines.size() && !oom; ++i)
        if (!m.decls[m.routines[i].decl].header) body.routine_body(i);
}

}  // namespace stone::checking
