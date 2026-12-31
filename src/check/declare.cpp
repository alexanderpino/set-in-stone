// Collects declarations from headers and scripts and resolves their types.
#include "internal.hpp"

namespace stone::checking {
namespace {

struct Declarer {
    Checker& c;
    CheckedModule& m;
    std::string_view type_variable;  // `E` of the signature being read
    Vec<std::uint8_t> list_memo;

    const Tree& tree(std::uint32_t file) const { return m.files[file]->tree; }

    static DeclKind decl_kind(Kind k) {
        switch (k) {
            case Kind::StructItem: return DeclKind::Struct;
            case Kind::EnumItem: return DeclKind::Enum;
            case Kind::StateItem: return DeclKind::State;
            case Kind::ComponentItem: return DeclKind::Component;
            case Kind::EventItem: return DeclKind::Event;
            case Kind::AssetItem: return DeclKind::Asset;
            case Kind::LetItem: return DeclKind::Const;
            case Kind::CommandItem: return DeclKind::Command;
            case Kind::TaskItem: return DeclKind::Task;
            case Kind::BehaviorItem: return DeclKind::Behavior;
            case Kind::FlowItem: return DeclKind::Flow;
            case Kind::SystemItem: return DeclKind::System;
            default: return DeclKind::Fn;
        }
    }

    static bool is_routine(DeclKind k) { return k >= DeclKind::Fn; }

    void add_item(std::uint32_t file, std::uint32_t node, std::string_view section) {
        const Tree& t = tree(file);
        const std::uint32_t name = name_token(t, node);
        if (name == kNoIndex) return;
        Decl d{};
        d.kind = decl_kind(kind_of(t, node));
        d.header = m.files[file]->header;
        const bool file_local = !d.header && (d.kind == DeclKind::Fn || d.kind == DeclKind::Const);
        d.shared = !file_local || find_token(t, node, "pub") != kNoIndex;
        d.readonly = find_token(t, node, "readonly") != kNoIndex;
        d.pure = find_token(t, node, "pure") != kNoIndex;
        d.external = find_token(t, node, "external") != kNoIndex;
        d.restarts = find_token(t, node, "restarts") != kNoIndex;
        d.file = file, d.node = node;
        const Range r = token_range(t, name);
        d.name_start = r.start, d.name_end = r.end;
        d.name = t.token_text(t.tokens[name]);
        d.section = section;
        d.type = Checker::basic(TypeKind::Unit);
        d.routine = kNoIndex;
        std::uint32_t twin = kNoIndex;
        c.decl_index.any(hash_of(d.name), [&](std::uint32_t i) {
            const Decl& other = m.decls[i];
            if (other.name != d.name || !((other.shared && d.shared) || other.file == d.file)) return false;
            twin = i;
            return true;
        });
        if (twin != kNoIndex) {
            c.report(d.header ? "H0004" : "E0102", c.name_place(d), {"`", d.name, "` is declared twice"}, {},
                     "give one of them another name", c.name_place(m.decls[twin]));
            return;
        }
        const auto index = static_cast<std::uint32_t>(m.decls.size());
        switch (d.kind) {
            case DeclKind::Struct: d.type = c.intern(TypeKind::Struct, kNoIndex, kNoIndex, 0, index); break;
            case DeclKind::Enum: d.type = c.intern(TypeKind::Enum, kNoIndex, kNoIndex, 0, index); break;
            case DeclKind::State: d.type = c.intern(TypeKind::State, kNoIndex, kNoIndex, 0, index); break;
            case DeclKind::Component: d.type = c.intern(TypeKind::Component, kNoIndex, kNoIndex, 0, index); break;
            case DeclKind::Event: d.type = c.intern(TypeKind::Event, kNoIndex, kNoIndex, 0, index); break;
            case DeclKind::Asset: d.type = c.intern(TypeKind::Asset, kNoIndex, kNoIndex, 0, index); break;
            default: break;
        }
        if (!m.decls.push(d) || !c.decl_index.add(hash_of(d.name), index)) c.oom = true;
    }

    void collect() {
        for (std::uint32_t f = 0; f < m.files.size(); ++f) {
            const Tree& t = tree(f);
            std::string_view section;
            Children items{t, t.root};
            for (std::uint32_t child; items.next(child) && !c.oom;) {
                if (!is_node(child)) continue;
                const std::uint32_t node = node_of(child);
                const Kind k = kind_of(t, node);
                if (k == Kind::HostItem) {
                    section = name_of(t, node);
                } else if (k == Kind::UseItem) {
                    continue;
                } else if (m.files[f]->header && section.empty()) {
                    c.report("H0006", c.place(f, node), {"a header item needs a `host` section before it"}, {},
                             "start the file with `host name`");
                } else {
                    add_item(f, node, section);
                }
            }
        }
    }

    void uses() {
        for (std::uint32_t f = 0; f < m.files.size(); ++f) {
            if (m.files[f]->header) continue;
            const Tree& t = tree(f);
            Children items{t, t.root};
            for (std::uint32_t child; items.next(child);) {
                if (!is_node(child) || kind_of(t, node_of(child)) != Kind::UseItem) continue;
                Children names{t, node_of(child)};
                for (std::uint32_t token; names.next(token);) {
                    if (is_node(token) || t.tokens[token].kind != Kind::Ident) continue;
                    const std::string_view name = token_name(t, token);
                    bool known = false;
                    for (const Decl& d : m.decls) known = known || (d.header && d.section == name);
                    // a section may be empty, so look at the `host` lines too
                    for (std::uint32_t h = 0; !known && h < m.files.size(); ++h) {
                        if (!m.files[h]->header) continue;
                        Children hosts{tree(h), tree(h).root};
                        for (std::uint32_t item; hosts.next(item);)
                            if (is_node(item) && kind_of(tree(h), node_of(item)) == Kind::HostItem)
                                known = known || name_of(tree(h), node_of(item)) == name;
                    }
                    const Range r = token_range(t, token);
                    if (!known)
                        c.report("E0104", {f, r.start, r.end}, {"no header declares `host ", name, "`"}, {},
                                 "pass its header with --host");
                    else if (!m.files[f]->uses.push(name))
                        c.oom = true;
                }
            }
        }
    }

    bool member(std::uint32_t decl, const Member& entry) {
        if (!c.add_member(decl, entry)) c.oom = true;
        return !c.oom;
    }

    void fields(std::uint32_t index) {
        const Decl d = m.decls[index];
        const Tree& t = tree(d.file);
        const std::uint32_t list = find_child(t, d.node, Kind::MemberList);
        m.decls[index].first_member = static_cast<std::uint32_t>(m.members.size());
        if (list == kNoIndex) return;
        std::uint32_t count = 0;
        Children entries{t, list};
        for (std::uint32_t child; entries.next(child) && !c.oom;) {
            if (!is_node(child)) continue;
            const std::uint32_t node = node_of(child);
            const Kind k = kind_of(t, node);
            if (k != Kind::FieldDecl && k != Kind::VariantDecl) continue;
            c.check_annotations(d.file, node);
            Member entry{};
            entry.name = name_of(t, node);
            entry.file = d.file, entry.node = node;
            entry.type = Checker::basic(TypeKind::Unit);
            if (c.find_member(Decl{m.decls[index]}, entry.name) != kNoIndex)
                c.report("E0102", c.place(d.file, node), {"`", entry.name, "` is declared twice"}, {}, "rename one");
            if (k == Kind::FieldDecl) {
                const std::uint32_t type_node = find_child(t, node, Kind::Type);
                if (type_node != kNoIndex) entry.type = c.type_from(d.file, type_node);
                entry.has_default = find_token(t, node, "=") != kNoIndex;
            } else {
                entry.first_payload = static_cast<std::uint32_t>(m.payloads.size());
                Children parts{t, node};
                for (std::uint32_t part; parts.next(part);) {
                    if (!is_node(part) || kind_of(t, node_of(part)) != Kind::Type) continue;
                    if (!m.payloads.push(c.type_from(d.file, node_of(part)))) c.oom = true;
                    ++entry.payload_count;
                }
            }
            if (!member(index, entry)) return;
            m.decls[index].member_count = ++count;
        }
    }

    void parameters(std::uint32_t index) {
        const Decl d = m.decls[index];
        const Tree& t = tree(d.file);
        m.decls[index].first_member = static_cast<std::uint32_t>(m.members.size());
        type_variable = {};
        std::uint32_t count = 0;
        const std::uint32_t list = find_child(t, d.node, Kind::ParamList);
        if (list != kNoIndex) {
            Children params{t, list};
            for (std::uint32_t child; params.next(child) && !c.oom;) {
                if (!is_node(child) || kind_of(t, node_of(child)) != Kind::Param) continue;
                const std::uint32_t node = node_of(child);
                Member p{};
                p.name = name_of(t, node);
                p.file = d.file, p.node = node;
                p.is_mut = find_token(t, node, "mut") != kNoIndex;
                p.type = Checker::basic(TypeKind::Error);
                const std::uint32_t type_node = find_child(t, node, Kind::Type);
                if (type_node != kNoIndex && find_token(t, type_node, "enum") != kNoIndex) {
                    p.is_enum_argument = true;
                    type_variable = name_of(t, type_node);
                    if (d.kind != DeclKind::Fn && d.kind != DeclKind::Task)
                        c.report("H0003", c.place(d.file, node), {"only a `fn` or `task` takes `enum E`"}, {},
                                 "name a declared type");
                } else if (type_node != kNoIndex) {
                    p.type = c.type_from(d.file, type_node);
                }
                if (!member(index, p)) return;
                m.decls[index].member_count = ++count;
            }
        }
        const std::uint32_t result = find_child(t, d.node, Kind::ReturnType);
        if (result != kNoIndex) {
            const std::uint32_t type_node = find_child(t, result, Kind::Type);
            if (type_node != kNoIndex) {
                if (!type_variable.empty() && name_of(t, type_node) == type_variable)
                    m.decls[index].type = c.intern(TypeKind::Enum);  // the enum the caller names
                else
                    m.decls[index].type = c.type_from(d.file, type_node);
            }
        }
    }

    void add_effect(std::uint32_t& head, std::uint32_t& tail, Effect effect) {
        effect.next = kNoIndex;
        const auto at = static_cast<std::uint32_t>(m.effects.size());
        if (!m.effects.push(effect)) {
            c.oom = true;
            return;
        }
        if (head == kNoIndex) head = at;
        else m.effects[tail].next = at;
        tail = at;
    }

    void header_effects(std::uint32_t index) {
        const Decl d = m.decls[index];
        const Tree& t = tree(d.file);
        std::uint32_t head = kNoIndex, tail = kNoIndex;
        bool stated = d.pure;
        Children clauses{t, d.node};
        for (std::uint32_t child; clauses.next(child);) {
            if (!is_node(child) || kind_of(t, node_of(child)) != Kind::EffectClause) continue;
            const std::uint32_t clause = node_of(child);
            const bool reads = find_token(t, clause, "reads") != kNoIndex;
            const bool writes = find_token(t, clause, "writes") != kNoIndex;
            stated = true;
            Children paths{t, clause};
            for (std::uint32_t path; paths.next(path);) {
                if (!is_node(path)) continue;
                std::string_view parts[2];
                int count = 0;
                Children words{t, node_of(path)};
                for (std::uint32_t word; words.next(word);)
                    if (!is_node(word) && token_name(t, word) != "." && count < 2) parts[count++] = token_name(t, word);
                if (!reads && !writes) continue;
                Effect e{EffectKind::ReadsAny, parts[1], kNoIndex, kNoIndex};
                if (parts[0] == "self") e.kind = writes ? EffectKind::WritesSelf : EffectKind::ReadsSelf;
                else if (parts[0] == "any") e.kind = writes ? EffectKind::WritesAny : EffectKind::ReadsAny;
                else if (parts[0] == "host") e.kind = writes ? EffectKind::WritesHost : EffectKind::ReadsHost;
                else {
                    e.kind = writes ? EffectKind::WritesAny : EffectKind::ReadsAny;
                    for (std::uint32_t p = 0; p < d.member_count; ++p)
                        if (m.members[d.first_member + p].name == parts[0]) e.param = p;
                    if (e.param == kNoIndex)
                        c.report("H0005", c.place(d.file, node_of(path)), {"`", parts[0], "` is not a parameter, self, any or host"},
                                 {}, "name what is read or written");
                }
                if (parts[1].empty())
                    c.report("H0005", c.place(d.file, node_of(path)), {"an effect needs a component or resource"}, {},
                             "write `self.Name`, `any.Name` or `host.Name`");
                add_effect(head, tail, e);
            }
        }
        if (!stated)
            c.report("H0001", c.name_place(d), {"`", d.name, "` states neither effects nor `pure`"},
                     {d.name_end, d.name_end, "", nullptr}, "add `pure` or `reads(..)`/`writes(..)`");
        m.routines[m.decls[index].routine].effects = head;
    }

    // Whether a value of this type holds a `List<T>` anywhere; asked once per type.
    bool holds_list(TypeId type, int depth = 0) {
        const TypeId key = c.resolve(type);
        while (list_memo.size() <= key)
            if (!list_memo.push(0)) {
                c.oom = true;
                return false;
            }
        if (list_memo[key] != 0) return list_memo[key] == 2;
        list_memo[key] = 1;
        const bool yes = find_list(key, depth);
        list_memo[key] = yes ? 2 : 1;
        return yes;
    }

    bool find_list(TypeId type, int depth) {
        const Type x = c.type(type);
        if (depth > 32) return false;
        if (x.kind == TypeKind::List) return true;
        if (x.kind == TypeKind::Option || x.kind == TypeKind::FixedList) return holds_list(x.a, depth + 1);
        if (x.kind == TypeKind::Result) return holds_list(x.a, depth + 1) || holds_list(x.b, depth + 1);
        if (x.kind == TypeKind::Enum && x.decl != kNoIndex) {
            const Decl& d = m.decls[x.decl];
            for (std::uint32_t i = 0; i < d.member_count; ++i) {
                const Member& v = m.members[d.first_member + i];
                for (std::uint32_t p = 0; p < v.payload_count; ++p)
                    if (holds_list(m.payloads[v.first_payload + p], depth + 1)) return true;
            }
        }
        if (x.kind == TypeKind::Struct) {
            const Decl& d = m.decls[x.decl];
            for (std::uint32_t i = 0; i < d.member_count; ++i)
                if (holds_list(m.members[d.first_member + i].type, depth + 1)) return true;
        }
        return false;
    }

    void resolve() {
        for (std::uint32_t i = 0; i < m.decls.size() && !c.oom; ++i) {
            const DeclKind k = m.decls[i].kind;
            if (k == DeclKind::Struct || k == DeclKind::Enum || k == DeclKind::State || k == DeclKind::Component ||
                k == DeclKind::Asset) {
                fields(i);
            } else if (k == DeclKind::Event || is_routine(k)) {
                parameters(i);
            } else if (k == DeclKind::Const) {
                const Decl& d = m.decls[i];
                const std::uint32_t type_node = find_child(tree(d.file), d.node, Kind::Type);
                m.decls[i].type = type_node != kNoIndex ? c.type_from(d.file, type_node) : c.new_var();
            }
            if (is_routine(k)) {
                Routine r{};
                r.decl = i;
                r.effects = kNoIndex;
                r.can_return = true;
                r.state = m.decls[i].header ? 2 : 0;
                m.decls[i].routine = static_cast<std::uint32_t>(m.routines.size());
                if (!m.routines.push(r)) {
                    c.oom = true;
                    return;
                }
                if (m.decls[i].header) header_effects(i);
            }
        }
    }

    static bool holds_values(DeclKind k) {
        return k == DeclKind::Struct || k == DeclKind::Enum || k == DeclKind::Component || k == DeclKind::Event;
    }

    struct Edge {
        std::uint32_t to, next;
    };

    // The declarations whose values a value of `type` contains. A `List<T>` points elsewhere.
    void contained(TypeId type, int depth, Vec<Edge>& edges, std::uint32_t& head) {
        const Type x = c.type(type);
        if (depth > 32) return;
        if (x.kind == TypeKind::Option || x.kind == TypeKind::FixedList || x.kind == TypeKind::Result) {
            contained(x.a, depth + 1, edges, head);
            if (x.kind == TypeKind::Result) contained(x.b, depth + 1, edges, head);
        } else if (x.kind == TypeKind::Struct || x.kind == TypeKind::Enum || x.kind == TypeKind::Component ||
                   x.kind == TypeKind::Event) {
            if (!edges.push({x.decl, head})) c.oom = true;
            else head = static_cast<std::uint32_t>(edges.size() - 1);
        }
    }

    // Tarjan's components with an explicit stack: each type is measured after what it contains, so no depth of
    // nesting recurses, and only what lies on a cycle is reported.
    void measure_types() {
        const auto count = static_cast<std::uint32_t>(m.decls.size());
        Vec<Edge> edges(m.allocator);
        Vec<std::uint32_t> next(m.allocator), index(m.allocator), low(m.allocator), open(m.allocator), work(m.allocator);
        Vec<std::uint8_t> on_stack(m.allocator), self_edge(m.allocator);
        for (std::uint32_t i = 0; i < count && !c.oom; ++i) {
            std::uint32_t head = kNoIndex;
            const Decl& d = m.decls[i];
            if (holds_values(d.kind))
                for (std::uint32_t f = 0; f < d.member_count; ++f) {
                    const Member& member_ = m.members[d.first_member + f];
                    if (d.kind != DeclKind::Enum) contained(member_.type, 0, edges, head);
                    else
                        for (std::uint32_t p = 0; p < member_.payload_count; ++p)
                            contained(m.payloads[member_.first_payload + p], 0, edges, head);
                }
            bool own = false;
            for (std::uint32_t e = head; e != kNoIndex; e = edges[e].next) own = own || edges[e].to == i;
            if (!next.push(head) || !index.push(0) || !low.push(0) || !on_stack.push(0) || !self_edge.push(own)) c.oom = true;
        }
        std::uint32_t order = 0;
        for (std::uint32_t root = 0; root < count && !c.oom; ++root) {
            if (!holds_values(m.decls[root].kind) || index[root] != 0) continue;
            const auto enter = [&](std::uint32_t v) {
                index[v] = low[v] = ++order;
                on_stack[v] = 1;
                if (!open.push(v) || !work.push(v)) c.oom = true;
            };
            enter(root);
            while (!work.empty() && !c.oom) {
                const std::uint32_t v = work.back();
                const std::uint32_t e = next[v];
                if (e != kNoIndex) {
                    next[v] = edges[e].next;
                    const std::uint32_t to = edges[e].to;
                    if (index[to] == 0) enter(to);
                    else if (on_stack[to] != 0 && index[to] < low[v]) low[v] = index[to];
                    continue;
                }
                work.pop();
                if (!work.empty() && low[v] < low[work.back()]) low[work.back()] = low[v];
                if (low[v] != index[v]) continue;
                std::size_t first = open.size();
                while (first > 0 && open[--first] != v) {}
                finish_component(open, first, open.size() - first > 1 || self_edge[v] != 0);
                for (std::size_t i = first; i < open.size(); ++i) on_stack[open[i]] = 0;
                open.truncate(first);
            }
        }
    }

    void finish_component(const Vec<std::uint32_t>& open, std::size_t first, bool cycle) {
        if (!cycle) {
            const Decl d = m.decls[open[first]];
            std::uint32_t size = 0, align = 1;
            c.layout(d.type, size, align);
            c.storable(d.type);
            holds_list(d.type);
            return;
        }
        std::uint32_t lowest = open[first];
        for (std::size_t i = first; i < open.size(); ++i) {
            if (open[i] < lowest) lowest = open[i];
            const TypeId type = m.decls[open[i]].type;
            if (Checker::TypeFacts* facts = c.facts_of(type)) facts->layout_state = 3, facts->storable_state = 2;
        }
        const Decl& d = m.decls[lowest];
        c.report("E0206", c.name_place(d), {"`", d.name, "` contains itself"}, {}, "hold an EntityId or an index instead");
    }

    void rules() {
        measure_types();
        for (std::uint32_t i = 0; i < m.decls.size() && !c.oom; ++i) {
            const Decl& d = m.decls[i];
            c.check_annotations(d.file, d.node);
            // a `state` is handed on whole: only a parameter has one
            if (d.kind == DeclKind::Struct || d.kind == DeclKind::Enum) {
                for (std::uint32_t f = 0; f < d.member_count; ++f) {
                    const Member& member_ = m.members[d.first_member + f];
                    bool state = d.kind == DeclKind::Struct && c.kind(member_.type) == TypeKind::State;
                    for (std::uint32_t p = 0; d.kind == DeclKind::Enum && p < member_.payload_count; ++p)
                        state = state || c.kind(m.payloads[member_.first_payload + p]) == TypeKind::State;
                    if (state)
                        c.report("E0501", c.place(member_.file, member_.node), {"a `state` is never copied"}, {},
                                 "hold an EntityId or the fields you need");
                }
            }
            if (d.kind >= DeclKind::Fn && c.kind(d.type) == TypeKind::State)
                c.report("E0501", c.name_place(d), {"`", d.name, "` cannot give back a `state`"}, {},
                         "change it through a `mut` parameter");
            if (d.kind == DeclKind::State || d.kind == DeclKind::Component) {
                for (std::uint32_t f = 0; f < d.member_count; ++f) {
                    const Member& field = m.members[d.first_member + f];
                    if (c.storable(field.type)) continue;
                    Text name(m.allocator);
                    c.type_name(field.type, name);
                    c.report("E0501", c.place(field.file, field.node),
                             {"`", view(name), "` cannot be kept in state or a component"}, {},
                             "use `List<T, N>` or `str<N>`");
                }
            }
            if (d.kind == DeclKind::Command || d.kind == DeclKind::Task) {
                for (std::uint32_t p = 0; p < d.member_count; ++p) {
                    const Member& param = m.members[d.first_member + p];
                    if (holds_list(param.type))
                        c.report("H0002", c.place(param.file, param.node), {"a command or task cannot take `List<T>`"}, {},
                                 "use `List<T, N>`");
                }
            }
        }
    }
};

}  // namespace

std::uint32_t Checker::find_decl(std::string_view name, std::uint32_t from_file, std::uint32_t* hidden) const {
    const CheckedFile& from = *m.files[from_file];
    std::uint32_t found = kNoIndex;
    decl_index.any(hash_of(name), [&](std::uint32_t i) {
        const Decl& d = m.decls[i];
        if (d.name != name) return false;
        bool visible = d.shared || d.file == from_file;
        if (visible && d.header && !from.header) {
            visible = false;
            for (std::string_view used : from.uses) visible = visible || used == d.section;
        }
        if (!visible) {
            if (hidden != nullptr) *hidden = i;
            return false;
        }
        // what the file declares itself comes before anything it can also see
        if (found == kNoIndex || d.file == from_file || (i < found && m.decls[found].file != from_file)) found = i;
        return false;
    });
    return found;
}

std::uint32_t Checker::find_member(const Decl& d, std::string_view name) const {
    std::uint32_t found = kNoIndex;
    member_index.any(hash_of(name, d.first_member), [&](std::uint32_t i) {
        if (i < d.first_member || i - d.first_member >= d.member_count || m.members[i].name != name) return false;
        found = i;
        return false;  // the first declared wins
    });
    return found;
}

bool Checker::add_member(std::uint32_t decl, const Member& member) {
    return m.members.push(member) && member_index.add(hash_of(member.name, m.decls[decl].first_member),
                                                      static_cast<std::uint32_t>(m.members.size() - 1));
}

bool Checker::first_time(std::uint64_t cause) {
    bool seen = false;
    error_index.any(cause, [&](std::uint32_t i) { return seen = i == kNoIndex - 1; });
    if (seen) return false;
    if (!error_index.add(cause, kNoIndex - 1)) oom = true;
    return true;
}

void Checker::report_missing_use(std::uint32_t file, Range at, std::uint32_t decl) {
    const Decl d = m.decls[decl];
    if (!first_time(hash_of(d.section, 0x1'0000'0000ull + file))) return;
    Text added(m.allocator);
    TextOut out{added};
    Fix fix;
    const Tree& t = m.files[file]->tree;
    const std::uint32_t use = find_child(t, t.root, Kind::UseItem);
    if (use != kNoIndex) {
        const Range u = node_range(t, use);
        out.put(", "), out.put(d.section);
        fix = {u.end, u.end, view(added), "certain"};
    } else {
        out.put("use "), out.put(d.section), out.put('\n');
        fix = {0, 0, view(added), "certain"};
    }
    if (out.failed) oom = true;
    report("E0103", {file, at.start, at.end}, {"`", d.name, "` needs `use ", d.section, "`"}, fix, nullptr, name_place(d));
}

int Checker::nesting(TypeId t) const {
    const Type x = m.types[t];
    if (x.kind != TypeKind::Option && x.kind != TypeKind::Result && x.kind != TypeKind::List && x.kind != TypeKind::FixedList)
        return 0;
    const int a = nesting(x.a), b = x.kind == TypeKind::Result ? nesting(x.b) : 0;
    return 1 + (a > b ? a : b);
}

TypeId Checker::type_from(std::uint32_t file, std::uint32_t type_node) {
    const Tree& t = m.files[file]->tree;
    const std::uint32_t name_at = name_token(t, type_node);
    const std::string_view name = token_name(t, name_at);
    const std::uint32_t args = find_child(t, type_node, Kind::GenericArgs);
    TypeId inner[2] = {basic(TypeKind::Error), basic(TypeKind::Error)};
    std::uint32_t types = 0, capacity = 0;
    bool sized = false;
    if (args != kNoIndex) {
        Children parts{t, args};
        for (std::uint32_t part; parts.next(part);) {
            if (is_node(part)) {
                if (types < 2) inner[types] = type_from(file, node_of(part));
                ++types;
            } else if (t.tokens[part].kind == Kind::Int) {
                sized = true;
                std::uint64_t n = 0;
                for (char digit : token_name(t, part)) n = n * 10 + static_cast<std::uint64_t>(digit - '0'), n = n > 0xFFFFFF ? 0xFFFFFF : n;
                capacity = static_cast<std::uint32_t>(n);
            }
        }
    }
    const Place at = place(file, type_node);
    if (find_token(t, type_node, "::") != kNoIndex) {
        report("E0201", at, {"a type has a single name"}, {}, "drop the `::` part");
        return basic(TypeKind::Error);
    }
    for (std::uint32_t i = 0; i < types && i < 2; ++i)
        if (kind(inner[i]) == TypeKind::State) {
            report("E0501", at, {"a `state` is never copied"}, {}, "pass the state itself as a parameter");
            return basic(TypeKind::Error);
        }
    // within the depth that sizes and cycles are followed to
    constexpr int kMaxWrapped = 16;
    for (std::uint32_t i = 0; i < types && i < 2; ++i)
        if (nesting(inner[i]) >= kMaxWrapped) {
            if (first_time(hash_of("nesting", 0x3'0000'0000ull + file)))
                report("E0211", at, {"this type is nested too deeply"}, {}, "name a part of it as a `struct`");
            return inner[i];
        }
    const auto arity = [&](bool ok, std::string_view shape) {
        if (!ok) report("E0204", at, {"write ", shape}, {}, "give the type arguments this type takes");
        return ok;
    };
    if (name == "Option") return arity(types == 1 && !sized, "`Option<T>`") ? intern(TypeKind::Option, inner[0]) : basic(TypeKind::Error);
    if (name == "Result")
        return arity(types == 2 && !sized, "`Result<T, E>`") ? intern(TypeKind::Result, inner[0], inner[1]) : basic(TypeKind::Error);
    if (name == "List") {
        if (!arity(types == 1, "`List<T>` or `List<T, N>`")) return basic(TypeKind::Error);
        return sized ? intern(TypeKind::FixedList, inner[0], kNoIndex, capacity) : intern(TypeKind::List, inner[0]);
    }
    if (name == "str" && sized) return arity(types == 0, "`str<N>`") ? intern(TypeKind::FixedStr, kNoIndex, kNoIndex, capacity) : basic(TypeKind::Error);
    static constexpr struct {
        const char* name;
        TypeKind kind;
    } kBuiltin[] = {{"bool", TypeKind::Bool},         {"i32", TypeKind::I32},   {"u32", TypeKind::U32},
                    {"i64", TypeKind::I64},           {"u64", TypeKind::U64},   {"f32", TypeKind::F32},
                    {"f64", TypeKind::F64},           {"str", TypeKind::Str},   {"Vec2", TypeKind::Vec2},
                    {"Vec3", TypeKind::Vec3},         {"Quat", TypeKind::Quat}, {"Color", TypeKind::Color},
                    {"EntityId", TypeKind::EntityId}, {"Time", TypeKind::Time}, {"Duration", TypeKind::Duration},
                    {"Angle", TypeKind::Angle}};
    for (const auto& b : kBuiltin)
        if (name == b.name) return arity(args == kNoIndex, "the type without arguments") ? basic(b.kind) : basic(TypeKind::Error);
    std::uint32_t hidden = kNoIndex;
    const std::uint32_t found = find_decl(name, file, &hidden);
    if (found != kNoIndex) {
        const Decl& d = m.decls[found];
        if (d.kind == DeclKind::Struct || d.kind == DeclKind::Enum || d.kind == DeclKind::State ||
            d.kind == DeclKind::Component || d.kind == DeclKind::Asset)
            return d.type;
    }
    const Range r = token_range(t, name_at);
    if (found == kNoIndex && hidden != kNoIndex && m.decls[hidden].header)
        report_missing_use(file, {r.start, r.end}, hidden);
    else if (name != "enum" && first_time(hash_of(name, 0x2'0000'0000ull + file)))
        report("E0201", {file, r.start, r.end}, {"unknown type `", name, "`"}, {}, "declare it or name a built-in type");
    return basic(TypeKind::Error);
}

void Checker::check_annotations(std::uint32_t file, std::uint32_t node) {
    const Tree& t = m.files[file]->tree;
    const Kind owner = kind_of(t, node);
    Children children{t, node};
    for (std::uint32_t child; children.next(child);) {
        if (!is_node(child) || kind_of(t, node_of(child)) != Kind::Annotation) continue;
        const std::uint32_t annotation = node_of(child);
        const std::string_view name = name_of(t, annotation);
        int strings = 0, values = 0;
        std::string_view key;
        bool shape = true;
        Children parts{t, annotation};
        for (std::uint32_t part; parts.next(part);) {
            if (is_node(part)) {
                const std::uint32_t value = node_of(part);
                std::uint32_t token = kNoIndex;
                Children literal{t, value};
                for (std::uint32_t l; literal.next(l);)
                    if (!is_node(l)) token = l;
                const bool text = kind_of(t, value) == Kind::LiteralExpr && token != kNoIndex && t.tokens[token].kind == Kind::String;
                ++values;
                if (text) ++strings;
                if (!key.empty() && !(name == "card" && key == "note" && text)) shape = false;
                key = {};
            } else if (token_name(t, part) == ":") {
                continue;
            } else if (t.tokens[part].kind == Kind::Ident && token_name(t, part) != name) {
                key = token_name(t, part);
            }
        }
        bool ok = false;
        if (name == "card") ok = shape && (values == 1 || values == 2) && strings == values && owner != Kind::VariantDecl;
        else if (name == "label") ok = shape && values == 1 && strings == 1 && owner == Kind::VariantDecl;
        else if (name == "range") ok = shape && values == 2 && owner == Kind::LetItem;
        if (!ok)
            report("E0706", place(file, annotation), {"`@", name, "` does not fit here"}, {},
                   "use `@card(\"title\", note: \"..\")`, `@label(\"key\")` on a variant or `@range(lo, hi)` on a `let`");
    }
}

void Checker::declare_all() {
    Declarer d{*this, m, {}, Vec<std::uint8_t>(m.allocator)};
    d.collect();
    if (!oom) d.uses();
    if (!oom) d.resolve();
    if (!oom) d.rules();
}

}  // namespace stone::checking
