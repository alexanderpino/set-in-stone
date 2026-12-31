// Rules that follow control: recursion, effects, certain waits, arm conflicts, checkpoints, what lives across a wait
// and the frame size (rules 9, 12, 15, 17, 19 and B4).
#include <algorithm>
#include <bit>

#include "internal.hpp"

namespace stone::checking {
namespace {

constexpr std::uint32_t kFrameLimit = 1024;
constexpr std::uint32_t kWaitPointBytes = 16;
constexpr std::uint32_t kStateBytes = 8;  // a state is passed by reference
constexpr std::uint32_t kPathDepth = 6;

// Exits of a construct that can be reached without a certain wait.
constexpr std::uint8_t kNormal = 1, kContinue = 2, kBreak = 4, kReturn = 8;

std::uint8_t then(std::uint8_t first, std::uint8_t second) {
    return static_cast<std::uint8_t>((first & ~kNormal) | ((first & kNormal) != 0 ? second : 0));
}

// A set of locals of one routine.
struct Live {
    Vec<std::uint64_t> words;

    Live(Allocator allocator, std::size_t count, bool& oom) : words(allocator) {
        for (std::size_t i = 0; i < (count + 63) / 64; ++i)
            if (!words.push(0)) oom = true;
    }
    Live(const Live& other, bool& oom) : words(other.words.allocator()) {
        if (!words.append(other.words.data(), other.words.size())) oom = true;
    }
    bool has(std::uint32_t i) const { return i / 64 < words.size() && ((words[i / 64] >> (i % 64)) & 1) != 0; }
    void add(std::uint32_t i) {
        if (i / 64 < words.size()) words[i / 64] |= std::uint64_t{1} << (i % 64);
    }
    void remove(std::uint32_t i) {
        if (i / 64 < words.size()) words[i / 64] &= ~(std::uint64_t{1} << (i % 64));
    }
    void unite(const Live& other) {
        for (std::size_t i = 0; i < words.size() && i < other.words.size(); ++i) words[i] |= other.words[i];
    }
    void assign(const Live& other) {
        for (std::size_t i = 0; i < words.size() && i < other.words.size(); ++i) words[i] = other.words[i];
    }
    bool equals(const Live& other) const {
        for (std::size_t i = 0; i < words.size() && i < other.words.size(); ++i)
            if (words[i] != other.words[i]) return false;
        return true;
    }
};

// What an arm writes: a local or a component of `self`, then field names. An index ends the path.
struct Path {
    std::uint32_t local;
    std::string_view component;
    std::string_view fields[kPathDepth];
    std::uint32_t depth;
    std::uint32_t node;
};

bool conflicts(const Path& a, const Path& b) {
    if (a.local != b.local || a.component != b.component) return false;
    for (std::uint32_t i = 0; i < a.depth && i < b.depth; ++i)
        if (a.fields[i] != b.fields[i]) return false;
    return true;
}

struct Found {
    EffectKind kind;
    std::string_view name;
    std::uint32_t node;
};

bool is_call_target(DeclKind k) { return k >= DeclKind::Fn && k != DeclKind::System; }

struct Flow {
    Checker& c;
    CheckedModule& m;
    std::uint32_t routine = 0;
    std::uint32_t file = 0;
    const Tree* tree = nullptr;
    bool report = true;  // off for routines that already have a type error
    bool script = false;
    Vec<Found> effects;
    Vec<std::uint32_t> cost;  // per node: bytes a wait point keeps
    Vec<std::uint8_t> reported_local;
    // the live set at the top of each loop, kept between passes over the routine
    Vec<std::uint32_t> loop_slot;  // per node, into `loop_words`
    Vec<std::uint64_t> loop_words;
    bool grew = false;
    Vec<std::uint32_t> touched;    // nodes whose side tables the next routine must reset
    HashIndex effect_index;        // into `effects`
    std::uint64_t held = 0;        // bytes of temporaries kept by the loops around

    explicit Flow(Checker& checker)
        : c(checker), m(checker.m), effects(checker.m.allocator), cost(checker.m.allocator),
          reported_local(checker.m.allocator), loop_slot(checker.m.allocator), loop_words(checker.m.allocator),
          touched(checker.m.allocator), effect_index(checker.m.allocator) {}

    const Tree& t() const { return *tree; }
    Kind kind(std::uint32_t node) const { return kind_of(t(), node); }
    Symbol symbol(std::uint32_t node) const { return m.files[file]->symbols[node]; }
    TypeId type_of(std::uint32_t node) const { return m.files[file]->types[node]; }
    Place place(std::uint32_t node) const { return c.place(file, node); }

    void error(const char* code, Place at, std::initializer_list<std::string_view> message, Fix fix = {},
               const char* hint = nullptr, Place declared = {0, 0, 0}) {
        if (report && !c.has_error_at(at.file, at.start)) c.report(code, at, message, fix, hint, declared);
    }

    // The routine a call or a `wait` call names, or kNoIndex.
    std::uint32_t callee(std::uint32_t node) const {
        if (kind(node) != Kind::CallExpr) return kNoIndex;
        const Symbol s = symbol(node);
        if (s.kind != SymbolKind::Decl || !is_call_target(m.decls[s.index].kind)) return kNoIndex;
        return m.decls[s.index].routine;
    }

    bool is_self(std::uint32_t node) const { return kind(node) == Kind::NameExpr && find_token(t(), node, "self") != kNoIndex; }

    // The last child of a `wait` that is not its `every` clause, and the form word.
    void wait_parts(std::uint32_t node, std::string_view& form, std::uint32_t& value) const {
        form = {};
        value = kNoIndex;
        Children children{t(), node};
        for (std::uint32_t child; children.next(child);) {
            if (is_node(child)) {
                if (kind(node_of(child)) != Kind::EveryClause) value = node_of(child);
            } else if (t().tokens[child].kind == Kind::Ident) {
                form = token_name(t(), child);
            }
        }
    }

    // A call of a behavior or flow that a `wait` waits for, or kNoIndex.
    std::uint32_t waited_call(std::uint32_t wait_node) const {
        std::string_view form;
        std::uint32_t value;
        wait_parts(wait_node, form, value);
        if (!form.empty() || value == kNoIndex) return kNoIndex;
        const std::uint32_t r = callee(value);
        if (r == kNoIndex) return kNoIndex;
        const DeclKind k = m.decls[m.routines[r].decl].kind;
        return k == DeclKind::Behavior || k == DeclKind::Flow ? r : kNoIndex;
    }

    // ---- effects (rule 19) ----

    void add_effect(EffectKind kind_, std::string_view name, std::uint32_t node) {
        const std::uint64_t hash = hash_of(name, static_cast<std::uint64_t>(kind_));
        if (effect_index.any(hash, [&](std::uint32_t i) { return effects[i].kind == kind_ && effects[i].name == name; })) return;
        if (!effects.push({kind_, name, node}) || !effect_index.add(hash, static_cast<std::uint32_t>(effects.size() - 1)))
            c.oom = true;
    }

    // The component of `self` a place goes through, or an empty name.
    std::string_view self_component(std::uint32_t node) const {
        const Kind k = kind(node);
        if (k == Kind::ParenExpr || k == Kind::IndexExpr) return self_component(node_child(t(), node));
        if (k != Kind::FieldExpr) return {};
        const std::uint32_t base = node_child(t(), node);
        if (base == kNoIndex) return {};
        if (is_self(base)) return name_of(t(), node);
        return self_component(base);
    }

    void write_to(std::uint32_t target, std::uint32_t at) {
        const std::string_view component = self_component(target);
        if (!component.empty()) add_effect(EffectKind::WritesSelf, component, at);
    }

    // The first arguments of a call, at most 16.
    std::uint32_t arguments_of(std::uint32_t node, std::uint32_t (&args)[16]) const {
        std::uint32_t count = 0;
        const std::uint32_t list = find_child(t(), node, Kind::ArgList);
        if (list != kNoIndex) {
            Children children{t(), list};
            for (std::uint32_t child; children.next(child) && count < 16;)
                if (is_node(child)) args[count++] = node_of(child);
        }
        return count;
    }

    // An effect on a parameter's entity is one on `self` when `self` is passed.
    Effect on_caller(const Decl& d, Effect e, const std::uint32_t (&args)[16], std::uint32_t count) const {
        if (!d.header || e.param == kNoIndex) return e;
        const bool own = e.param < count && is_self(args[e.param]);
        const bool writes = e.kind == EffectKind::WritesAny;
        e.kind = own ? (writes ? EffectKind::WritesSelf : EffectKind::ReadsSelf)
                     : (writes ? EffectKind::WritesAny : EffectKind::ReadsAny);
        return e;
    }

    void call_effects(std::uint32_t node, std::uint32_t r) {
        const Decl d = m.decls[m.routines[r].decl];
        const bool flow = m.decls[m.routines[routine].decl].kind == DeclKind::Flow;
        if (d.kind == DeclKind::Command) {
            add_effect(EffectKind::Emits, d.name, node);
            return;
        }
        std::uint32_t args[16];
        const std::uint32_t count = arguments_of(node, args);
        bool reaches_self = false, writes_elsewhere = false;
        for (std::uint32_t i = m.routines[r].effects; i != kNoIndex; i = m.effects[i].next) {
            const Effect e = on_caller(d, m.effects[i], args, count);
            const bool on_self = e.kind == EffectKind::ReadsSelf || e.kind == EffectKind::WritesSelf;
            if (d.kind == DeclKind::Task) {
                if (on_self) {
                    reaches_self = true;
                    add_effect(e.kind, e.name, node);
                } else if (e.kind == EffectKind::WritesAny || e.kind == EffectKind::WritesHost) {
                    writes_elsewhere = true;
                }
            } else {
                reaches_self = reaches_self || on_self;
                add_effect(e.kind, e.name, node);
            }
        }
        if (writes_elsewhere) add_effect(EffectKind::Emits, d.name, node);
        if (flow && reaches_self)
            error("E0707", place(node), {"a flow has no entity, and `", d.name, "` acts on `self`"}, {},
                  "call it from a behavior", c.name_place(d));
    }

    void gather(std::uint32_t node) {
        const Kind k = kind(node);
        if (k == Kind::FieldExpr) {
            const std::uint32_t base = node_child(t(), node);
            const Symbol s = symbol(node);
            if (base != kNoIndex && s.kind == SymbolKind::Decl && m.decls[s.index].kind == DeclKind::Component)
                add_effect(is_self(base) ? EffectKind::ReadsSelf : EffectKind::ReadsAny, m.decls[s.index].name, node);
        } else if (k == Kind::AssignStmt || k == Kind::HoldStmt) {
            const std::uint32_t target = node_child(t(), node);
            if (target != kNoIndex) write_to(target, node);
        } else if (k == Kind::MutArg) {
            const std::uint32_t target = node_child(t(), node);
            if (target != kNoIndex) write_to(target, node);
        } else if (k == Kind::CallExpr) {
            const Symbol s = symbol(node);
            if (s.kind == SymbolKind::Method && s.index != static_cast<std::uint32_t>(Builtin::Len)) {
                const std::uint32_t field = node_child(t(), node);
                const std::uint32_t base = field == kNoIndex ? kNoIndex : node_child(t(), field);
                if (base != kNoIndex) write_to(base, node);
            } else if (s.kind == SymbolKind::Builtin &&
                       (s.index == static_cast<std::uint32_t>(Builtin::Near) || s.index == static_cast<std::uint32_t>(Builtin::All))) {
                const std::uint32_t list = find_child(t(), node, Kind::ArgList);
                std::uint32_t last = kNoIndex;
                if (list != kNoIndex) {
                    Children children{t(), list};
                    for (std::uint32_t child; children.next(child);)
                        if (is_node(child)) last = node_of(child);
                }
                if (last != kNoIndex && symbol(last).kind == SymbolKind::Decl)
                    add_effect(EffectKind::ReadsAny, m.decls[symbol(last).index].name, node);
            } else {
                const std::uint32_t r = callee(node);
                if (r != kNoIndex) call_effects(node, r);
            }
        }
        for (std::uint32_t child : t().children_of(node))
            if (is_node(child)) gather(node_of(child));
    }

    void store_effects() {
        std::uint32_t head = kNoIndex, tail = kNoIndex;
        for (const Found& e : effects) {
            const auto at = static_cast<std::uint32_t>(m.effects.size());
            if (!m.effects.push({e.kind, e.name, kNoIndex, kNoIndex})) {
                c.oom = true;
                return;
            }
            if (head == kNoIndex) head = at;
            else m.effects[tail].next = at;
            tail = at;
        }
        m.routines[routine].effects = head;
    }

    // The words of a path in an effect clause.
    int path_words(std::uint32_t path, std::string_view (&parts)[2]) const {
        int count = 0;
        Children words{t(), path};
        for (std::uint32_t word; words.next(word);) {
            if (is_node(word) || token_name(t(), word) == ".") continue;
            if (count < 2) parts[count] = token_name(t(), word);
            ++count;
        }
        return count;
    }

    static std::string_view scope_of(EffectKind k) {
        switch (k) {
            case EffectKind::ReadsSelf: case EffectKind::WritesSelf: return "self";
            case EffectKind::ReadsAny: case EffectKind::WritesAny: return "any";
            case EffectKind::ReadsHost: case EffectKind::WritesHost: return "host";
            default: return {};
        }
    }

    static std::uint64_t written_key(std::string_view scope, std::string_view name) { return hash_of(name, hash_of(scope)); }

    // The paths of one clause, checked and indexed by what they name.
    void index_clause(std::uint32_t clause, bool emits, HashIndex& named) {
        Children paths{t(), clause};
        for (std::uint32_t child; paths.next(child) && !c.oom;) {
            if (!is_node(child)) continue;
            const std::uint32_t path = node_of(child);
            std::string_view parts[2];
            const int count = path_words(path, parts);
            bool known;
            if (emits) {
                const std::uint32_t decl = c.find_decl(parts[0], file);
                const std::uint32_t any_decl = decl != kNoIndex ? decl : hidden_decl(parts[0]);
                known = count == 1 && any_decl != kNoIndex &&
                        (m.decls[any_decl].kind == DeclKind::Command || m.decls[any_decl].kind == DeclKind::Task);
                parts[1] = parts[0], parts[0] = {};
            } else {
                // a resource has no declaration; a component does, in any loaded section
                const std::uint32_t decl = parts[0] == "host" ? kNoIndex : hidden_decl(parts[1]);
                known = count == 2 && (parts[0] == "host" || ((parts[0] == "self" || parts[0] == "any") && decl != kNoIndex &&
                                                              m.decls[decl].kind == DeclKind::Component));
            }
            if (!known)
                error("E0203", place(path), {emits ? "no command or task has this name" : "an effect names `self.X`, `any.X` or `host.R`"},
                      {}, "name what exists");
            if (!named.add(written_key(parts[0], parts[1]), path)) c.oom = true;
        }
    }

    // A declaration of this name, seen or not.
    std::uint32_t hidden_decl(std::string_view name) const {
        std::uint32_t hidden = kNoIndex;
        const std::uint32_t found = c.find_decl(name, file, &hidden);
        return found != kNoIndex ? found : hidden;
    }

    bool covers(const HashIndex& named, const Found& e) const {
        const std::string_view scope = scope_of(e.kind);
        return named.any(written_key(scope, e.name), [&](std::uint32_t path) {
            std::string_view parts[2];
            const int count = path_words(path, parts);
            return scope.empty() ? count == 1 && parts[0] == e.name : count == 2 && parts[0] == scope && parts[1] == e.name;
        });
    }

    static EffectKind writing(EffectKind read) {
        return read == EffectKind::ReadsSelf ? EffectKind::WritesSelf
               : read == EffectKind::ReadsAny ? EffectKind::WritesAny : EffectKind::WritesHost;
    }

    // A written clause must cover what is inferred.
    void check_written(std::uint32_t decl_node) {
        std::uint32_t reads = kNoIndex, writes = kNoIndex, emits = kNoIndex;
        Children clauses{t(), decl_node};
        for (std::uint32_t child; clauses.next(child);) {
            if (!is_node(child) || kind(node_of(child)) != Kind::EffectClause) continue;
            const std::uint32_t clause = node_of(child);
            if (find_token(t(), clause, "reads") != kNoIndex) reads = clause;
            else if (find_token(t(), clause, "writes") != kNoIndex) writes = clause;
            else emits = clause;
        }
        HashIndex named[3] = {HashIndex(m.allocator), HashIndex(m.allocator), HashIndex(m.allocator)};
        if (reads != kNoIndex) index_clause(reads, false, named[0]);
        if (writes != kNoIndex) index_clause(writes, false, named[1]);
        if (emits != kNoIndex) index_clause(emits, true, named[2]);
        std::uint32_t failing = kNoIndex;
        int incomplete = 0;
        Text added(m.allocator);
        TextOut out{added};
        const std::uint32_t clause_of[3] = {reads, writes, emits};
        for (int which = 0; which < 3; ++which) {
            const std::uint32_t clause = clause_of[which];
            if (clause == kNoIndex) continue;
            Text missing(m.allocator);
            TextOut list{missing};
            for (const Found& e : effects) {
                const bool read = e.kind == EffectKind::ReadsSelf || e.kind == EffectKind::ReadsAny || e.kind == EffectKind::ReadsHost;
                const bool write = e.kind == EffectKind::WritesSelf || e.kind == EffectKind::WritesAny || e.kind == EffectKind::WritesHost;
                if (which == 0 ? !read : which == 1 ? !write : e.kind != EffectKind::Emits) continue;
                if (covers(named[which], e)) continue;
                // writing includes reading, whether the writes are written down or inferred
                if (read) {
                    const Found as_write{writing(e.kind), e.name, e.node};
                    const std::uint64_t hash = hash_of(e.name, static_cast<std::uint64_t>(as_write.kind));
                    const bool inferred = effect_index.any(
                        hash, [&](std::uint32_t i) { return effects[i].kind == as_write.kind && effects[i].name == e.name; });
                    if (writes != kNoIndex ? covers(named[1], as_write) : inferred) continue;
                }
                if (!missing.empty()) list.put(", ");
                if (e.kind != EffectKind::Emits)
                    list.put(e.kind == EffectKind::ReadsSelf || e.kind == EffectKind::WritesSelf ? "self."
                             : e.kind == EffectKind::ReadsAny || e.kind == EffectKind::WritesAny ? "any." : "host.");
                list.put(e.name);
            }
            if (missing.empty()) continue;
            ++incomplete;
            if (failing == kNoIndex) {
                failing = clause;
                out.put(view(missing));
            }
            if (list.failed) c.oom = true;
        }
        if (failing == kNoIndex) return;
        const Range r = node_range(t(), failing);
        const std::uint32_t close = find_token(t(), failing, ")");
        Text insertion(m.allocator);
        TextOut text{insertion};
        Fix fix;
        if (close != kNoIndex) {
            const std::uint32_t at = t().tokens[close].offset;
            const bool empty_list = find_child(t(), failing, Kind::PathExpr) == kNoIndex;
            if (!empty_list) text.put(", ");
            text.put(view(added));
            fix = {at, at, view(insertion), incomplete == 1 ? "certain" : "likely"};
        }
        if (text.failed || out.failed) c.oom = true;
        error("E0704", {file, r.start, r.end}, {"the effect list misses `", view(added), "`"}, fix, "list every effect");
    }

    // ---- certain waits (rule 15) ----

    std::uint8_t quiet_children(std::uint32_t node) {
        std::uint8_t mask = kNormal;
        for (std::uint32_t child : t().children_of(node))
            if (is_node(child)) mask = then(mask, quiet(node_of(child)));
        return mask;
    }

    std::uint8_t arm_quiet(std::uint32_t arm) {
        std::uint8_t mask = kNormal;
        for (std::uint32_t child : t().children_of(arm)) {
            if (!is_node(child)) continue;
            const Kind k = kind(node_of(child));
            if (k != Kind::Pattern && k != Kind::Annotation) mask = quiet(node_of(child));
        }
        return mask;
    }

    void around(std::uint32_t loop_node, std::uint8_t body) {
        if (script && (body & (kNormal | kContinue)) != 0)
            error("E0602", place(loop_node), {"a way around this loop has no certain wait"}, {}, "add `wait tick` on that path");
    }

    std::uint8_t quiet(std::uint32_t node) {
        switch (kind(node)) {
            case Kind::Annotation: return kNormal;
            case Kind::ReturnStmt: return then(quiet_children(node), kReturn);
            case Kind::BreakStmt: return kBreak;
            case Kind::ContinueStmt: return kContinue;
            case Kind::WaitExpr: {
                const std::uint8_t before = quiet_children(node);
                std::string_view form;
                std::uint32_t value;
                wait_parts(node, form, value);
                const std::uint32_t r = waited_call(node);
                const bool may_be_quiet = r != kNoIndex && m.routines[r].may_return_without_waiting;
                return may_be_quiet ? before : static_cast<std::uint8_t>(before & ~kNormal);
            }
            case Kind::LoopStmt: {
                const std::uint32_t body = find_child(t(), node, Kind::Block);
                const std::uint8_t mask = body == kNoIndex ? kNormal : quiet(body);
                around(node, mask);
                std::uint8_t out = mask & kReturn;
                if ((mask & kBreak) != 0) out |= kNormal;
                return out;
            }
            case Kind::WhileStmt: case Kind::ForStmt: {
                const bool is_while = kind(node) == Kind::WhileStmt;
                const std::uint32_t body = find_child(t(), node, Kind::Block);
                const std::uint32_t head = node_child(t(), node, 0);
                const std::uint8_t before = head != kNoIndex && head != body ? quiet(head) : kNormal;
                const std::uint8_t mask = body == kNoIndex ? kNormal : quiet(body);
                if (is_while) around(node, mask);
                return then(before, static_cast<std::uint8_t>(kNormal | (mask & kReturn)));
            }
            case Kind::IfExpr: case Kind::IfLetExpr: {
                const std::uint32_t body = find_child(t(), node, Kind::Block);
                const std::uint32_t other = find_child(t(), node, Kind::ElseClause);
                std::uint8_t before = kNormal;
                for (std::uint32_t child : t().children_of(node)) {
                    if (!is_node(child)) continue;
                    const std::uint32_t n = node_of(child);
                    if (n != body && n != other) before = then(before, quiet(n));
                }
                std::uint8_t branches = body == kNoIndex ? kNormal : quiet(body);
                branches |= other == kNoIndex ? kNormal : quiet_children(other);
                return then(before, branches);
            }
            case Kind::MatchExpr: case Kind::RaceExpr: case Kind::SyncExpr: {
                const std::uint32_t list = find_child(t(), node, Kind::ArmList);
                if (list == kNoIndex) return kNormal;
                const std::uint32_t subject = node_child(t(), node, 0);
                const std::uint8_t before = subject != kNoIndex && subject != list ? quiet(subject) : kNormal;
                const bool all_needed = kind(node) == Kind::SyncExpr;
                std::uint8_t exits = 0;
                bool all_normal = true;
                Children children{t(), list};
                for (std::uint32_t child; children.next(child);) {
                    if (!is_node(child)) continue;
                    const std::uint8_t mask = arm_quiet(node_of(child));
                    exits |= mask;
                    all_normal = all_normal && (mask & kNormal) != 0;
                }
                if (all_needed && !all_normal) exits &= static_cast<std::uint8_t>(~kNormal);
                return then(before, exits);
            }
            case Kind::BinaryExpr: {
                // the right side of `&&` and `||` may not run
                const bool shortcut = find_token(t(), node, "&&") != kNoIndex || find_token(t(), node, "||") != kNoIndex;
                if (!shortcut) return quiet_children(node);
                std::uint8_t mask = kNormal;
                bool first = true;
                for (std::uint32_t child : t().children_of(node)) {
                    if (!is_node(child)) continue;
                    const std::uint8_t part = quiet(node_of(child));
                    mask = then(mask, first ? part : static_cast<std::uint8_t>(part | kNormal));
                    first = false;
                }
                return mask;
            }
            default: return quiet_children(node);
        }
    }

    // ---- arms (rule 12) ----

    // The path of a place; false when the expression is not one.
    bool path_of(std::uint32_t node, Path& out) const {
        const Kind k = kind(node);
        if (k == Kind::ParenExpr) return path_of(node_child(t(), node), out);
        if (k == Kind::NameExpr) {
            const Symbol s = symbol(node);
            if (s.kind != SymbolKind::Local) return false;
            out.local = s.index;
            return true;
        }
        if (k == Kind::IndexExpr) {
            if (!path_of(node_child(t(), node), out)) return false;
            out.depth |= kIndexed;
            return true;
        }
        if (k != Kind::FieldExpr) return false;
        const std::uint32_t base = node_child(t(), node);
        if (base == kNoIndex) return false;
        if (is_self(base)) {
            out.component = name_of(t(), node);
            return true;
        }
        if (!path_of(base, out)) return false;
        if ((out.depth & kIndexed) == 0 && out.depth < kPathDepth) out.fields[out.depth++] = name_of(t(), node);
        return true;
    }
    static constexpr std::uint32_t kIndexed = 0x8000'0000u;

    void add_write(Vec<Path>& out, std::uint32_t target, std::uint32_t at, std::uint32_t arm_start) {
        Path p{kNoIndex, {}, {}, 0, at};
        if (!path_of(target, p)) return;
        p.depth &= ~kIndexed;
        // a local declared inside the arm is its own
        if (p.local != kNoIndex && m.locals[p.local].start >= arm_start) return;
        if (!out.push(p)) c.oom = true;
    }

    void writes_of(std::uint32_t node, std::uint32_t arm_start, Vec<Path>& out) {
        const Kind k = kind(node);
        if (k == Kind::AssignStmt || k == Kind::HoldStmt || k == Kind::MutArg) {
            const std::uint32_t target = node_child(t(), node);
            if (target != kNoIndex) add_write(out, target, node, arm_start);
        } else if (k == Kind::CallExpr) {
            const Symbol s = symbol(node);
            if (s.kind == SymbolKind::Method && s.index != static_cast<std::uint32_t>(Builtin::Len)) {
                const std::uint32_t field = node_child(t(), node);
                const std::uint32_t base = field == kNoIndex ? kNoIndex : node_child(t(), field);
                if (base != kNoIndex) add_write(out, base, node, arm_start);
            }
            const std::uint32_t r = callee(node);
            if (r != kNoIndex && m.decls[m.routines[r].decl].kind != DeclKind::Command) {
                const Decl d = m.decls[m.routines[r].decl];
                std::uint32_t args[16];
                const std::uint32_t count = arguments_of(node, args);
                for (std::uint32_t i = m.routines[r].effects; i != kNoIndex; i = m.effects[i].next) {
                    const Effect e = on_caller(d, m.effects[i], args, count);
                    if (e.kind == EffectKind::WritesSelf && !out.push({kNoIndex, e.name, {}, 0, node})) c.oom = true;
                }
            }
        }
        for (std::uint32_t child : t().children_of(node))
            if (is_node(child)) writes_of(node_of(child), arm_start, out);
    }

    void arm_conflicts(std::uint32_t node) {
        const std::uint32_t list = find_child(t(), node, Kind::ArmList);
        if (list == kNoIndex) return;
        Vec<Path> before(m.allocator);  // the paths of the arms above
        HashIndex whole(m.allocator), starts(m.allocator);
        Children children{t(), list};
        for (std::uint32_t child; children.next(child) && !c.oom;) {
            if (!is_node(child)) continue;
            Vec<Path> mine(m.allocator);
            writes_of(node_of(child), node_range(t(), node_of(child)).start, mine);
            for (const Path& a : mine) {
                std::uint32_t other = kNoIndex;
                const auto meet = [&](std::uint32_t i) {
                    if (!conflicts(a, before[i])) return false;
                    other = i;
                    return true;
                };
                std::uint64_t hash = hash_of(a.component, a.local);
                for (std::uint32_t n = 0; other == kNoIndex; ++n) {
                    whole.any(hash, meet);  // an earlier path that `a` starts with
                    if (n == a.depth) break;
                    hash = hash_of(a.fields[n], hash);
                }
                if (other == kNoIndex) starts.any(hash, meet);  // an earlier path that starts with `a`
                if (other == kNoIndex) continue;
                const std::string_view what = a.local != kNoIndex ? m.locals[a.local].name : a.component;
                error("E0603", place(a.node), {"two arms write `", what, "`"}, {}, "let one arm write it",
                      place(before[other].node));
                return;
            }
            for (const Path& a : mine) {
                std::uint64_t hash = hash_of(a.component, a.local);
                const auto index = static_cast<std::uint32_t>(before.size());
                bool known = false;
                std::uint64_t full = hash;
                for (std::uint32_t n = 0; n < a.depth; ++n) full = hash_of(a.fields[n], full);
                whole.any(full, [&](std::uint32_t i) { return known = before[i].depth == a.depth && conflicts(a, before[i]); });
                if (known) continue;
                if (!before.push(a) || !whole.add(full, index)) c.oom = true;
                for (std::uint32_t n = 0; n <= a.depth && !c.oom; ++n) {
                    // one entry per start is enough to find a path under it
                    const auto shares = [&](std::uint32_t i) {
                        Path left = a, right = before[i];
                        if (right.depth < n) return false;
                        left.depth = right.depth = n;
                        return conflicts(left, right);
                    };
                    if (!starts.any(hash, shares) && !starts.add(hash, index))
                        c.oom = true;
                    if (n < a.depth) hash = hash_of(a.fields[n], hash);
                }
            }
        }
    }

    void all_arm_conflicts(std::uint32_t node) {
        if (kind(node) == Kind::RaceExpr || kind(node) == Kind::SyncExpr) arm_conflicts(node);
        for (std::uint32_t child : t().children_of(node))
            if (is_node(child)) all_arm_conflicts(node_of(child));
    }

    // ---- checkpoints (rule 17) ----

    struct Checkpoint {
        std::uint32_t at, node;
    };

    // `checkpoints` are in source order.
    void collect_checkpoint_uses(std::uint32_t node, const Vec<Checkpoint>& checkpoints) {
        const Kind k = kind(node);
        if (k == Kind::NameExpr) {
            const Symbol s = symbol(node);
            if (s.kind == SymbolKind::Local && !m.locals[s.index].is_param && reported_local[s.index - first_local()] == 0) {
                // the first checkpoint after the declaration decides
                const Checkpoint* first = std::upper_bound(
                    checkpoints.begin(), checkpoints.end(), m.locals[s.index].start,
                    [](std::uint32_t start, const Checkpoint& checkpoint) { return start < checkpoint.at; });
                if (first != checkpoints.end() && node_range(t(), node).start > first->at) {
                    reported_local[s.index - first_local()] = 1;
                    error("E0606", place(node), {"`", m.locals[s.index].name, "` does not survive the `checkpoint` before this"},
                          {}, "keep it in `state`, or declare it after the checkpoint", place(first->node));
                }
            }
        } else if (k == Kind::CallExpr) {
            const std::uint32_t r = callee(node);
            if (r != kNoIndex && m.routines[r].has_checkpoint)
                error("E0606", place(node), {"a script with a `checkpoint` cannot be called"}, {}, "start it on its own",
                      c.name_place(m.decls[m.routines[r].decl]));
        }
        for (std::uint32_t child : t().children_of(node))
            if (is_node(child)) collect_checkpoint_uses(node_of(child), checkpoints);
    }

    std::uint32_t first_local() const { return m.routines[routine].first_local; }

    void checkpoints(std::uint32_t body) {
        Vec<Checkpoint> seen(m.allocator);
        HashIndex names(m.allocator);
        std::uint32_t hold = kNoIndex;
        Children statements{t(), body};
        for (std::uint32_t child; statements.next(child) && !c.oom;) {
            if (!is_node(child)) continue;
            const std::uint32_t node = node_of(child);
            if (kind(node) == Kind::HoldStmt) hold = node;
            if (kind(node) != Kind::CheckpointStmt) continue;
            const std::string_view name = name_of(t(), node);
            names.any(hash_of(name), [&](std::uint32_t i) {
                if (name_of(t(), seen[i].node) != name) return false;
                error("E0606", place(node), {"checkpoint `", name, "` is named twice"}, {}, "rename one", place(seen[i].node));
                return true;
            });
            if (hold != kNoIndex)
                error("E0606", place(node), {"a `hold` cannot span a `checkpoint`"}, {}, "hold after the checkpoint, or in a block",
                      place(hold));
            if (!seen.push({node_range(t(), node).start, node}) ||
                !names.add(hash_of(name), static_cast<std::uint32_t>(seen.size() - 1)))
                c.oom = true;
        }
        collect_checkpoint_uses(body, seen);
    }

    // ---- what lives across a wait (rule 9) ----

    struct Exits {
        const Live* on_break;
        const Live* on_continue;
    };

    std::uint32_t local_bit(std::uint32_t local) const { return local - first_local(); }
    std::uint32_t local_count() const { return m.routines[routine].local_count; }

    void use(std::uint32_t node, Live& live) {
        if (kind(node) == Kind::NameExpr) {
            const Symbol s = symbol(node);
            if (s.kind == SymbolKind::Local && s.index >= first_local()) live.add(local_bit(s.index));
        }
        for (std::uint32_t child : t().children_of(node))
            if (is_node(child)) use(node_of(child), live);
    }

    // What is bound by the patterns directly under `node`.
    void unbind(std::uint32_t node, Live& live) {
        if (kind(node) == Kind::Pattern) {
            const Symbol s = symbol(node);
            if (s.kind == SymbolKind::Local) live.remove(local_bit(s.index));
        }
        for (std::uint32_t child : t().children_of(node))
            if (is_node(child)) unbind(node_of(child), live);
    }

    void keep(std::uint32_t node, const Live& live, std::uint32_t extra) {
        std::uint64_t bytes = held;
        for (std::size_t word = 0; word < live.words.size(); ++word)
        for (std::uint64_t left = live.words[word]; left != 0; left &= left - 1) {
            const auto i = static_cast<std::uint32_t>(word * 64 + static_cast<std::size_t>(std::countr_zero(left)));
            const Local& local = m.locals[first_local() + i];
            std::uint32_t size = kStateBytes, align = 1;
            if (!local.is_state && !c.layout(local.type, size, align)) size = 0;
            bytes += size;
            if (local.is_state || c.storable(local.type) || reported_local[i] != 0) continue;
            reported_local[i] = 1;
            Text type_name(m.allocator);
            c.type_name(local.type, type_name);
            error("E0502", place(node), {"`", local.name, "` (", view(type_name), ") is still used after this wait"}, {},
                  "copy what you need into data that can be kept, or read it again after the wait",
                  {local.file, local.start, local.end});
        }
        bytes += std::uint64_t{extra} + kWaitPointBytes;
        const std::uint32_t capped = bytes > 0x4000'0000u ? 0x4000'0000u : static_cast<std::uint32_t>(bytes);
        if (cost[node] == 0 && !touched.push(node)) c.oom = true;
        if (capped > cost[node]) cost[node] = capped;
    }

    // Children from last to first.
    void backward_children(std::uint32_t node, Live& live, const Exits& exits) {
        const auto children = t().children_of(node);
        for (std::size_t i = children.size(); i > 0; --i)
            if (is_node(children[i - 1])) backward(node_of(children[i - 1]), live, exits);
    }

    void backward_arm(std::uint32_t arm, Live& live, const Exits& exits) {
        std::uint32_t body = kNoIndex;
        for (std::uint32_t child : t().children_of(arm)) {
            if (!is_node(child)) continue;
            const Kind k = kind(node_of(child));
            if (k != Kind::Pattern && k != Kind::Annotation) body = node_of(child);
        }
        if (body != kNoIndex) backward(body, live, exits);
        unbind(arm, live);
    }

    // Turns "live after `node`" into "live before it".
    void backward(std::uint32_t node, Live& live, const Exits& exits) {
        if (c.oom) return;
        switch (kind(node)) {
            case Kind::Annotation: case Kind::Pattern: case Kind::Type: return;
            case Kind::NameExpr: use(node, live); return;
            case Kind::ReturnStmt: {
                for (std::size_t i = 0; i < live.words.size(); ++i) live.words[i] = 0;
                backward_children(node, live, exits);
                return;
            }
            case Kind::BreakStmt:
                if (exits.on_break != nullptr) live.assign(*exits.on_break);
                return;
            case Kind::ContinueStmt:
                if (exits.on_continue != nullptr) live.assign(*exits.on_continue);
                return;
            case Kind::LetStmt: {
                const Symbol s = symbol(node);
                if (s.kind == SymbolKind::Local) live.remove(local_bit(s.index));
                backward_children(node, live, exits);
                return;
            }
            case Kind::AssignStmt: {
                const std::uint32_t target = node_child(t(), node, 0), value = node_child(t(), node, 1);
                if (target == kNoIndex || value == kNoIndex) return;
                const bool whole = kind(target) == Kind::NameExpr && symbol(target).kind == SymbolKind::Local &&
                                   find_token(t(), node, "=") != kNoIndex && !m.locals[symbol(target).index].is_state;
                if (whole) live.remove(local_bit(symbol(target).index));
                else use(target, live);
                backward(value, live, exits);
                return;
            }
            case Kind::WaitExpr: {
                std::string_view form;
                std::uint32_t value;
                wait_parts(node, form, value);
                if (form == "forever") {
                    for (std::size_t i = 0; i < live.words.size(); ++i) live.words[i] = 0;
                }
                // `until`, `some` and event filters are read again after every suspension
                if (form == "until" || form == "some" || form == "on") {
                    if (value != kNoIndex) use(value, live);
                    const std::uint32_t every = find_child(t(), node, Kind::EveryClause);
                    if (every != kNoIndex) use(every, live);
                }
                const std::uint32_t r = waited_call(node);
                keep(node, live, r != kNoIndex ? m.routines[r].frame_bytes : 0);
                backward_children(node, live, exits);
                return;
            }
            case Kind::IfExpr: case Kind::IfLetExpr: {
                const std::uint32_t body = find_child(t(), node, Kind::Block);
                const std::uint32_t other = find_child(t(), node, Kind::ElseClause);
                Live otherwise(live, c.oom);
                if (other != kNoIndex) backward_children(other, otherwise, exits);
                if (body != kNoIndex) backward(body, live, exits);
                unbind(node, live);  // only the pattern binds here; inner ones are gone already
                live.unite(otherwise);
                const auto children = t().children_of(node);
                for (std::size_t i = children.size(); i > 0; --i) {
                    const std::uint32_t child = children[i - 1];
                    if (is_node(child) && node_of(child) != body && node_of(child) != other)
                        backward(node_of(child), live, exits);
                }
                return;
            }
            case Kind::MatchExpr: case Kind::RaceExpr: case Kind::SyncExpr: {
                const std::uint32_t list = find_child(t(), node, Kind::ArmList);
                if (list == kNoIndex) return;
                const Live after(live, c.oom);
                Live entry(live, c.oom);
                for (std::size_t i = 0; i < entry.words.size(); ++i) entry.words[i] = 0;
                Children children{t(), list};
                bool any = false;
                for (std::uint32_t child; children.next(child);) {
                    if (!is_node(child)) continue;
                    Live arm(after, c.oom);
                    backward_arm(node_of(child), arm, exits);
                    entry.unite(arm);
                    any = true;
                }
                if (any) live.assign(entry);
                const std::uint32_t subject = node_child(t(), node, 0);
                if (subject != kNoIndex && subject != list) backward(subject, live, exits);
                return;
            }
            case Kind::LoopStmt: case Kind::WhileStmt: case Kind::ForStmt: loop_backward(node, live, exits); return;
            default: backward_children(node, live, exits); return;
        }
    }

    // One pass over the body from the remembered top; `run` repeats the routine until no top grows. Iterating each
    // loop on its own would visit a body once per combination of the loops around it.
    void loop_backward(std::uint32_t node, Live& live, const Exits& exits) {
        const std::uint32_t body = find_child(t(), node, Kind::Block);
        std::uint32_t head = node_child(t(), node, 0);
        if (head == body) head = kNoIndex;
        const Live after(live, c.oom);
        const Kind k = kind(node);
        const bool is_for = k == Kind::ForStmt;
        const Symbol variable = is_for ? symbol(node) : Symbol{SymbolKind::None, 0, 0};
        if (loop_slot[node] == kNoIndex) {
            loop_slot[node] = static_cast<std::uint32_t>(loop_words.size());
            if (!touched.push(node)) c.oom = true;
            for (std::size_t i = 0; i < after.words.size(); ++i)
                if (!loop_words.push(0)) c.oom = true;
        }
        if (c.oom) return;
        const std::uint32_t slot = loop_slot[node];
        Live top(after, c.oom);
        for (std::size_t i = 0; i < top.words.size(); ++i) top.words[i] = loop_words[slot + i];
        if (k != Kind::LoopStmt) top.unite(after);
        Live next(top, c.oom);
        std::uint64_t temporary = 0;
        if (is_for && head != kNoIndex && !names_storage(head)) {
            std::uint32_t size = 0, align = 1;
            if (c.layout(type_of(head), size, align) && c.kind(type_of(head)) == TypeKind::FixedList) temporary = size;
            if (temporary != 0 && !c.storable(type_of(head)) && body != kNoIndex && waits_inside(body))
                error("E0502", place(head), {"this list cannot be kept across a wait"}, {}, "walk a list of fixed data");
        }
        held += temporary;
        if (body != kNoIndex) backward(body, next, Exits{&after, &top});
        held -= temporary;
        if (variable.kind == SymbolKind::Local) next.remove(local_bit(variable.index));
        if (head != kNoIndex) {
            if (is_for) use(head, next);  // the list is kept for the whole loop
            else backward(head, next, exits);
        }
        if (k != Kind::LoopStmt) next.unite(after);
        next.unite(top);
        for (std::size_t i = 0; i < next.words.size() && !c.oom; ++i)
            if (loop_words[slot + i] != next.words[i]) loop_words[slot + i] = next.words[i], grew = true;
        live.assign(next);
        if (is_for && head != kNoIndex) {
            const TypeId over = type_of(head);
            if (c.kind(over) == TypeKind::List && body != kNoIndex && waits_inside(body))
                error("E0502", place(head), {"a `List` cannot be walked across a wait"}, {}, "copy it into a `List<T, N>`");
            backward(head, live, exits);
        }
    }

    // A local, or a field of one: what already has its place in the frame or in a `state`.
    bool names_storage(std::uint32_t node) const {
        const Kind k = kind(node);
        if (k == Kind::NameExpr) return symbol(node).kind == SymbolKind::Local;
        if (k != Kind::ParenExpr && k != Kind::FieldExpr && k != Kind::IndexExpr) return false;
        const std::uint32_t base = node_child(t(), node);
        return base != kNoIndex && names_storage(base);
    }

    bool waits_inside(std::uint32_t node) const {
        if (kind(node) == Kind::WaitExpr) return true;
        for (std::uint32_t child : t().children_of(node))
            if (is_node(child) && waits_inside(node_of(child))) return true;
        return false;
    }

    // ---- frame (B4) ----

    std::uint32_t frame(std::uint32_t node) const {
        std::uint64_t most = 0, sum = 0;
        for (std::uint32_t child : t().children_of(node)) {
            if (!is_node(child)) continue;
            const std::uint64_t part = frame(node_of(child));
            sum += part;
            if (part > most) most = part;
        }
        // arms are suspended side by side; everything else is one after another
        const bool side_by_side = kind(node) == Kind::ArmList && arms_are_suspended_together(node);
        std::uint64_t total = side_by_side ? sum : most;
        if (cost[node] > total) total = cost[node];
        return total > 0x4000'0000u ? 0x4000'0000u : static_cast<std::uint32_t>(total);
    }

    // True for the arms of `race` and `sync`, not of `match`.
    bool arms_are_suspended_together(std::uint32_t list) const {
        Children children{t(), list};
        for (std::uint32_t child; children.next(child);)
            if (is_node(child)) return kind(node_of(child)) == Kind::RaceArm;
        return false;
    }

    // The arm list with side-by-side arms that weighs most.
    std::uint32_t heaviest_arms(std::uint32_t node, std::uint32_t& weight) const {
        std::uint32_t found = kNoIndex;
        if (kind(node) == Kind::ArmList && arms_are_suspended_together(node)) {
            weight = frame(node);
            return node;
        }
        for (std::uint32_t child : t().children_of(node)) {
            if (!is_node(child)) continue;
            std::uint32_t w = 0;
            const std::uint32_t inner = heaviest_arms(node_of(child), w);
            if (inner != kNoIndex && w > weight) weight = w, found = inner;
        }
        return found;
    }

    void check_frame(const Decl& d, std::uint32_t body) {
        const std::uint32_t bytes = frame(body);
        m.routines[routine].frame_bytes = bytes;
        if (bytes <= kFrameLimit) return;
        Text message(m.allocator);
        TextOut out{message};
        out.put("the frame is "), out.number(bytes), out.put(" bytes, over 1024");
        std::uint32_t weight = 0;
        const std::uint32_t list = heaviest_arms(body, weight);
        if (list != kNoIndex) {
            Children children{t(), list};
            const char* separator = ": ";
            int shown = 0;
            for (std::uint32_t child; shown < 8 && children.next(child);) {
                if (!is_node(child)) continue;
                out.put(separator), out.put("arm `"), out.put(name_of(t(), node_of(child))), out.put("` "),
                    out.number(frame(node_of(child)));
                separator = ", ";
                ++shown;
            }
        }
        if (out.failed) c.oom = true;
        error("E0802", c.name_place(d), {view(message)}, {}, "keep less across a wait, or split the script");
    }

    void inherit_loops(std::uint32_t node) {
        const std::uint32_t r = callee(node);
        if (r != kNoIndex && m.routines[r].has_loop) m.routines[routine].has_loop = true;
        for (std::uint32_t child : t().children_of(node))
            if (is_node(child)) inherit_loops(node_of(child));
    }

    // ---- one routine ----

    void run(std::uint32_t index, bool failed) {
        routine = index;
        const Decl d = m.decls[m.routines[index].decl];
        file = d.file;
        tree = &m.files[file]->tree;
        report = !failed;
        script = d.kind == DeclKind::Behavior || d.kind == DeclKind::Flow;
        const std::uint32_t body = find_child(t(), d.node, Kind::Block);
        effects.clear();
        effect_index.truncate(0);
        for (std::uint32_t node : touched) cost[node] = 0, loop_slot[node] = kNoIndex;
        touched.clear();
        loop_words.clear();
        held = 0;
        reported_local.clear();
        while (cost.size() < t().nodes.size() && !c.oom)
            if (!cost.push(0) || !loop_slot.push(kNoIndex)) c.oom = true;
        for (std::uint32_t i = 0; i < local_count(); ++i)
            if (!reported_local.push(0)) c.oom = true;
        if (c.oom || body == kNoIndex) return;

        inherit_loops(body);
        if (d.kind == DeclKind::System) {
            for (std::uint32_t i = 0; i < d.member_count; ++i) {
                const Member& p = m.members[d.first_member + i];
                if (c.kind(p.type) != TypeKind::Component) continue;
                add_effect(p.is_mut ? EffectKind::WritesAny : EffectKind::ReadsAny, m.decls[c.type(p.type).decl].name, d.node);
            }
            system_reads(body);
        }
        gather(body);
        Children clauses{t(), d.node};
        for (std::uint32_t child; clauses.next(child);)
            if (is_node(child) && (kind(node_of(child)) == Kind::RequiresClause || kind(node_of(child)) == Kind::EnsuresClause)) {
                gather(node_of(child));
                if (d.kind == DeclKind::System) system_reads(node_of(child));
            }
        check_written(d.node);
        store_effects();

        const std::uint8_t mask = quiet(body);
        m.routines[index].may_return_without_waiting = (mask & (kNormal | kReturn)) != 0;
        if (script) {
            all_arm_conflicts(body);
            checkpoints(body);
            for (std::uint32_t i = 0; i < local_count(); ++i) reported_local[i] = 0;
            do {
                grew = false;
                Live live(m.allocator, local_count(), c.oom);
                backward(body, live, Exits{nullptr, nullptr});
            } while (grew && !c.oom);
            check_frame(d, body);
        }
    }

    // A system may not read `any.X` for a component it writes, also through the functions it calls.
    void system_reads(std::uint32_t node) {
        const Decl d = m.decls[m.routines[routine].decl];
        const auto written = [&](std::string_view name) {
            for (std::uint32_t i = 0; i < d.member_count; ++i) {
                const Member& p = m.members[d.first_member + i];
                if (p.is_mut && c.kind(p.type) == TypeKind::Component && m.decls[c.type(p.type).decl].name == name) return true;
            }
            return false;
        };
        const Symbol s = symbol(node);
        if (kind(node) == Kind::FieldExpr && s.kind == SymbolKind::Decl && m.decls[s.index].kind == DeclKind::Component) {
            if (written(m.decls[s.index].name))
                error("E0703", place(node), {"a system that writes `", m.decls[s.index].name, "` may not read it on another entity"},
                      {}, "keep what you need in another component");
        }
        if (kind(node) == Kind::CallExpr && s.kind == SymbolKind::Builtin &&
            (s.index == static_cast<std::uint32_t>(Builtin::Near) || s.index == static_cast<std::uint32_t>(Builtin::All))) {
            std::uint32_t args[16];
            const std::uint32_t count = arguments_of(node, args);
            if (count != 0 && symbol(args[count - 1]).kind == SymbolKind::Decl && written(m.decls[symbol(args[count - 1]).index].name))
                error("E0703", place(node), {"this reads `any.", m.decls[symbol(args[count - 1]).index].name,
                                             "`, which the system writes"}, {}, "pass the value in instead");
        }
        const std::uint32_t r = callee(node);
        if (r != kNoIndex && m.decls[m.routines[r].decl].kind == DeclKind::Fn) {
            if (m.routines[r].has_loop)
                error("E0702", place(node), {"a system does not loop, also not through what it calls"}, {},
                      "call a function without loops", c.name_place(m.decls[m.routines[r].decl]));
            for (std::uint32_t i = m.routines[r].effects; i != kNoIndex; i = m.effects[i].next)
                if (m.effects[i].kind == EffectKind::Emits)
                    error("E0703", place(node), {"a system emits no commands, also not through what it calls"}, {},
                          "emit from a behavior", c.name_place(m.decls[m.routines[r].decl]));
        }
        if (r != kNoIndex)
            for (std::uint32_t i = m.routines[r].effects; i != kNoIndex; i = m.effects[i].next)
                if (m.effects[i].kind == EffectKind::ReadsAny && written(m.effects[i].name))
                    error("E0703", place(node), {"this reads `any.", m.effects[i].name, "`, which the system writes"}, {},
                          "pass the value in instead");
        for (std::uint32_t child : t().children_of(node))
            if (is_node(child)) system_reads(node_of(child));
    }
};

// Calls between script routines, as lists per caller.
struct Edge {
    std::uint32_t to, node, next;
};

void calls_in(const CheckedModule& m, std::uint32_t file, std::uint32_t node, Vec<Edge>& edges, std::uint32_t& head, bool& oom) {
    const Tree& tree = m.files[file]->tree;
    const Symbol s = m.files[file]->symbols[node];
    if (kind_of(tree, node) == Kind::CallExpr && s.kind == SymbolKind::Decl && is_call_target(m.decls[s.index].kind) &&
        !m.decls[s.index].header) {
        if (!edges.push({m.decls[s.index].routine, node, head})) oom = true;
        else head = static_cast<std::uint32_t>(edges.size() - 1);
    }
    for (std::uint32_t child : tree.children_of(node))
        if (is_node(child)) calls_in(m, file, node_of(child), edges, head, oom);
}

}  // namespace

void Checker::check_flow() {
    Vec<Edge> edges(m.allocator);
    Vec<std::uint32_t> heads(m.allocator);
    Vec<std::uint32_t> broken(m.allocator);  // flags: routine has a type error
    for (std::uint32_t i = 0; i < m.routines.size(); ++i) {
        std::uint32_t head = kNoIndex;
        const Decl& d = m.decls[m.routines[i].decl];
        if (!d.header) calls_in(m, d.file, d.node, edges, head, oom);
        if (!heads.push(head) || !broken.push(0)) oom = true;
    }
    if (oom) return;
    for (std::uint32_t i : failed_routines) broken[i] = 1;

    Flow flow(*this);
    // depth first with an explicit stack, callees before callers
    Vec<std::uint32_t> stack(m.allocator);
    Vec<std::uint32_t> next_edge(m.allocator);
    for (std::uint32_t i = 0; i < m.routines.size(); ++i)
        if (!next_edge.push(heads[i])) {
            oom = true;
            return;
        }
    for (std::uint32_t root = 0; root < m.routines.size() && !oom; ++root) {
        if (m.routines[root].state != 0) continue;
        stack.clear();
        if (!stack.push(root)) oom = true;
        m.routines[root].state = 1;
        while (!stack.empty() && !oom) {
            const std::uint32_t at = stack.back();
            const std::uint32_t edge = next_edge[at];
            if (edge != kNoIndex) {
                next_edge[at] = edges[edge].next;
                const std::uint32_t to = edges[edge].to;
                if (m.routines[to].state == 1) {
                    const Decl& d = m.decls[m.routines[at].decl];
                    const Decl& target = m.decls[m.routines[to].decl];
                    report("E0106", place(d.file, edges[edge].node), {"`", target.name, "` calls itself through this"}, {},
                           "use a loop", name_place(target));
                } else if (m.routines[to].state == 0) {
                    m.routines[to].state = 1;
                    if (!stack.push(to)) oom = true;
                }
                continue;
            }
            flow.run(at, broken[at] != 0);
            m.routines[at].state = 2;
            stack.pop();
        }
    }
}

}  // namespace stone::checking
