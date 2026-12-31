// The type table, unification and layouts.
#include "internal.hpp"

namespace stone::checking {
namespace {
constexpr int kMaxTypeDepth = 32;
}

bool Checker::setup_types() {
    for (std::uint8_t k = 0; k <= static_cast<std::uint8_t>(TypeKind::Angle); ++k)
        if (!m.types.push(Type{static_cast<TypeKind>(k), 0, kNoIndex, kNoIndex, 0, kNoIndex})) return false;
    return true;
}

TypeId Checker::intern(TypeKind k, TypeId a, TypeId b, std::uint32_t count, std::uint32_t decl) {
    const std::uint32_t key[] = {static_cast<std::uint32_t>(k), a, b, count, decl};
    const std::uint64_t hash = hash_of(std::string_view(reinterpret_cast<const char*>(key), sizeof key));
    TypeId found = kNoIndex;
    type_index.any(hash, [&](std::uint32_t i) {
        const Type& t = m.types[i];
        if (t.kind != k || t.a != a || t.b != b || t.count != count || t.decl != decl) return false;
        found = i;
        return true;
    });
    if (found != kNoIndex) return found;
    if (!m.types.push(Type{k, 0, a, b, count, decl}) || !type_index.add(hash, static_cast<std::uint32_t>(m.types.size() - 1))) {
        oom = true;
        return basic(TypeKind::Error);
    }
    return static_cast<TypeId>(m.types.size() - 1);
}

TypeId Checker::new_var(std::uint8_t constraint) {
    if (!m.types.push(Type{TypeKind::Var, constraint, kNoIndex, kNoIndex, 0, kNoIndex})) {
        oom = true;
        return basic(TypeKind::Error);
    }
    return static_cast<TypeId>(m.types.size() - 1);
}

TypeId Checker::resolve(TypeId t) const {
    while (m.types[t].kind == TypeKind::Var && m.types[t].a != kNoIndex) t = m.types[t].a;
    return t;
}

bool Checker::is_integer(TypeId t) const {
    const Type& x = type(t);
    return (x.kind >= TypeKind::I32 && x.kind <= TypeKind::U64) ||
           (x.kind == TypeKind::Var && (x.constraint == 1 || x.constraint == 3));
}
bool Checker::is_float(TypeId t) const {
    const Type& x = type(t);
    return x.kind == TypeKind::F32 || x.kind == TypeKind::F64 || (x.kind == TypeKind::Var && x.constraint == 2);
}

bool Checker::visit(TypeId t) {
    while (marks.size() <= t)
        if (!marks.push(0)) {
            oom = true;
            return false;
        }
    if (marks[t] == visit_round) return false;
    marks[t] = visit_round;
    return true;
}

bool Checker::occurs(TypeId var, TypeId in) {
    ++visit_round;
    pending.clear();
    if (!pending.push(in)) oom = true;
    while (!pending.empty() && !oom) {
        const TypeId t = resolve(pending.back());
        pending.pop();
        if (t == var) return true;
        if (!visit(t)) continue;
        const Type& x = m.types[t];
        if ((x.a != kNoIndex && !pending.push(x.a)) || (x.b != kNoIndex && !pending.push(x.b))) oom = true;
    }
    return false;
}

bool Checker::unify(TypeId x, TypeId y) {
    int steps = 512;
    return unify_bounded(x, y, 0, steps);
}

// Bounded, because types that share parts would otherwise be compared once per path.
bool Checker::unify_bounded(TypeId x, TypeId y, int depth, int& steps) {
    x = resolve(x);
    y = resolve(y);
    if (x == y) return true;
    if (depth > kMaxTypeDepth || --steps < 0) return false;
    const Type a = m.types[x], b = m.types[y];
    if (a.kind == TypeKind::Error || b.kind == TypeKind::Error || a.kind == TypeKind::Never || b.kind == TypeKind::Never)
        return true;
    // constraints: 0 anything, 1 an integer, 2 a float, 3 a signed integer
    const auto bind = [&](TypeId var, TypeId other) {
        const Type v = m.types[var], o = m.types[other];
        const bool integer = v.constraint == 1 || v.constraint == 3;
        if (v.constraint != 0) {
            if (o.kind == TypeKind::Var) {
                if (o.constraint != 0 && integer != (o.constraint != 2)) return false;
                if (o.constraint == 0 || (v.constraint == 3 && o.constraint == 1)) {
                    m.types[other].a = var;
                    return true;
                }
            } else if (integer ? !is_integer(other) : !is_float(other)) {
                return false;
            } else if (v.constraint == 3 && (o.kind == TypeKind::U32 || o.kind == TypeKind::U64)) {
                return false;
            }
        }
        if (occurs(var, other)) return false;
        m.types[var].a = other;
        return true;
    };
    if (a.kind == TypeKind::Var) return bind(x, y);
    if (b.kind == TypeKind::Var) return bind(y, x);
    if (a.kind != b.kind || a.count != b.count || a.decl != b.decl) return false;
    if ((a.a == kNoIndex) != (b.a == kNoIndex) || (a.b == kNoIndex) != (b.b == kNoIndex)) return false;
    return (a.a == kNoIndex || unify_bounded(a.a, b.a, depth + 1, steps)) &&
           (a.b == kNoIndex || unify_bounded(a.b, b.b, depth + 1, steps));
}

bool Checker::assignable(TypeId from, TypeId to) {
    const TypeKind f = kind(from), t = kind(to);
    // text is copied between `str` and `str<N>`
    if (t == TypeKind::FixedStr && (f == TypeKind::Str || f == TypeKind::FixedStr)) return true;
    if (t == TypeKind::Str && f == TypeKind::FixedStr) return true;
    return unify(from, to);
}

void Checker::type_name(TypeId t, Text& out, int depth) const {
    static constexpr const char* kNames[] = {"?",   "()",  "!",    "bool", "i32",  "u32",      "i64",  "u64",
                                             "f32", "f64", "str",  "Vec2", "Vec3", "Quat",     "Color", "EntityId",
                                             "Time", "Duration", "Angle"};
    TextOut o{out};
    const Type& x = type(t);
    if (x.kind <= TypeKind::Angle) {
        o.put(kNames[static_cast<int>(x.kind)]);
        return;
    }
    // a name is for people: deeper than this it says nothing, and shared parts would repeat without end
    constexpr int kNamedDepth = 5;
    if (depth >= kNamedDepth) {
        o.put("..");
        return;
    }
    const auto inner = [&](TypeId i) { type_name(i, out, depth + 1); };
    switch (x.kind) {
        case TypeKind::Option: o.put("Option<"), inner(x.a), o.put('>'); break;
        case TypeKind::Result: o.put("Result<"), inner(x.a), o.put(", "), inner(x.b), o.put('>'); break;
        case TypeKind::List: o.put("List<"), inner(x.a), o.put('>'); break;
        case TypeKind::FixedList: o.put("List<"), inner(x.a), o.put(", "), o.number(x.count), o.put('>'); break;
        case TypeKind::FixedStr: o.put("str<"), o.number(x.count), o.put('>'); break;
        case TypeKind::Range: o.put("range"); break;
        case TypeKind::Var: o.put(x.constraint == 2 ? "float" : x.constraint != 0 ? "integer" : "_"); break;
        default: o.put(x.decl == kNoIndex ? "?" : m.decls[x.decl].name); break;
    }
}

Checker::TypeFacts* Checker::facts_of(TypeId t) {
    while (facts.size() <= t)
        if (!facts.push(TypeFacts{0, 1, 0, 0})) {
            oom = true;
            return nullptr;
        }
    return &facts[t];
}

bool Checker::storable(TypeId t, int depth) {
    t = resolve(t);
    TypeFacts* known = facts_of(t);
    if (known == nullptr) return true;
    if (known->storable_state >= 2) return known->storable_state == 2;
    if (known->storable_state == 1 || depth > kMaxTypeDepth) return false;
    known->storable_state = 1;
    const bool yes = compute_storable(t, depth);
    if (TypeFacts* done = facts_of(t)) done->storable_state = yes ? 2 : 3;
    return yes;
}

bool Checker::compute_storable(TypeId t, int depth) {
    const Type& x = type(t);
    switch (x.kind) {
        case TypeKind::Str: case TypeKind::List: case TypeKind::Range: case TypeKind::State: return false;
        case TypeKind::Option: case TypeKind::FixedList: return storable(x.a, depth + 1);
        case TypeKind::Result: return storable(x.a, depth + 1) && storable(x.b, depth + 1);
        case TypeKind::Struct: case TypeKind::Component: case TypeKind::Event: {
            const Decl& d = m.decls[x.decl];
            for (std::uint32_t i = 0; i < d.member_count; ++i)
                if (!storable(m.members[d.first_member + i].type, depth + 1)) return false;
            return true;
        }
        case TypeKind::Enum: {
            const Decl& d = m.decls[x.decl];
            for (std::uint32_t i = 0; i < d.member_count; ++i) {
                const Member& v = m.members[d.first_member + i];
                for (std::uint32_t p = 0; p < v.payload_count; ++p)
                    if (!storable(m.payloads[v.first_payload + p], depth + 1)) return false;
            }
            return true;
        }
        default: return true;
    }
}

bool Checker::layout(TypeId t, std::uint32_t& size, std::uint32_t& align, int depth) {
    t = resolve(t);
    TypeFacts* known = facts_of(t);
    if (known == nullptr) return false;
    if (known->layout_state == 2) {
        size = known->size, align = known->align;
        return true;
    }
    if (known->layout_state != 0 || depth > kMaxTypeDepth) return false;
    known->layout_state = 1;
    const bool ok = compute_layout(t, size, align, depth);
    if (TypeFacts* done = facts_of(t)) {
        done->layout_state = ok ? 2 : 3;
        if (ok) done->size = size, done->align = static_cast<std::uint8_t>(align);
    }
    return ok;
}

bool Checker::compute_layout(TypeId t, std::uint32_t& size, std::uint32_t& align, int depth) {
    const Type& x = type(t);
    const auto round = [](std::uint64_t n, std::uint32_t to) { return (n + to - 1) / to * to; };
    constexpr std::uint64_t kCap = 1u << 30;
    const auto set = [&](std::uint64_t s, std::uint32_t a) {
        size = static_cast<std::uint32_t>(s > kCap ? kCap : s);
        align = a;
        return true;
    };
    std::uint32_t s = 0, a = 1;
    switch (x.kind) {
        case TypeKind::Bool: return set(1, 1);
        case TypeKind::I32: case TypeKind::U32: case TypeKind::F32: case TypeKind::Angle: return set(4, 4);
        case TypeKind::I64: case TypeKind::U64: case TypeKind::F64: case TypeKind::EntityId: case TypeKind::Time:
        case TypeKind::Duration: case TypeKind::Asset: case TypeKind::State: return set(8, 8);
        case TypeKind::Vec2: return set(8, 4);
        case TypeKind::Vec3: return set(12, 4);
        case TypeKind::Quat: case TypeKind::Color: return set(16, 4);
        case TypeKind::Str: return set(16, 8);
        case TypeKind::List: return set(24, 8);
        case TypeKind::FixedStr: return set(round(4ull + x.count, 4), 4);
        case TypeKind::FixedList: {
            if (!layout(x.a, s, a, depth + 1)) return false;
            const std::uint32_t outer = a > 4 ? a : 4;
            return set(round(round(4, a) + std::uint64_t{x.count} * s, outer), outer);
        }
        case TypeKind::Option: case TypeKind::Result: {
            std::uint32_t s2 = 0, a2 = 1;
            if (!layout(x.a, s, a, depth + 1)) return false;
            if (x.kind == TypeKind::Result && !layout(x.b, s2, a2, depth + 1)) return false;
            const std::uint32_t inner = a > a2 ? a : a2;
            const std::uint32_t outer = inner > 4 ? inner : 4;
            return set(round(round(4, inner) + (s > s2 ? s : s2), outer), outer);
        }
        case TypeKind::Struct: case TypeKind::Component: case TypeKind::Event: {
            const Decl& d = m.decls[x.decl];
            std::uint64_t total = 0;
            std::uint32_t most = 1;
            for (std::uint32_t i = 0; i < d.member_count; ++i) {
                if (!layout(m.members[d.first_member + i].type, s, a, depth + 1)) return false;
                total = round(total, a) + s;
                if (total > kCap) total = kCap;
                if (a > most) most = a;
            }
            return set(round(total, most), most);
        }
        case TypeKind::Enum: {
            const Decl& d = m.decls[x.decl];
            std::uint64_t largest = 0;
            std::uint32_t most = 4;
            for (std::uint32_t i = 0; i < d.member_count; ++i) {
                const Member& v = m.members[d.first_member + i];
                std::uint64_t total = 0;
                for (std::uint32_t p = 0; p < v.payload_count; ++p) {
                    if (!layout(m.payloads[v.first_payload + p], s, a, depth + 1)) return false;
                    total = round(total, a) + s;
                    if (total > kCap) total = kCap;
                    if (a > most) most = a;
                }
                if (total > largest) largest = total;
            }
            return set(round(round(4, most) + largest, most), most);
        }
        default: return set(0, 1);
    }
}

}  // namespace stone::checking
