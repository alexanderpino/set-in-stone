// The checker: host headers plus scripts in, diagnostics and a checked module out.
// Design: openspec change add-stone-checker.
#pragma once

#include <span>

#include "stone/syntax.hpp"

namespace stone {

inline constexpr std::uint32_t kNoIndex = 0xFFFF'FFFFu;
using TypeId = std::uint32_t;

enum class TypeKind : std::uint8_t {
    Error, Unit, Never, Bool, I32, U32, I64, U64, F32, F64, Str, Vec2, Vec3, Quat, Color, EntityId, Time, Duration,
    Angle, Option, Result, List, FixedList, FixedStr, Range,
    Struct, Enum, State, Component, Asset, Event,  // `decl`
    Var                                            // inference only
};

struct Type {
    TypeKind kind;
    std::uint8_t constraint;  // of a Var: 0 any, 1 integer literal, 2 float literal
    TypeId a, b;              // element, or Ok and Err; the binding of a Var
    std::uint32_t count;      // capacity of a FixedList or FixedStr
    std::uint32_t decl;
};

enum class DeclKind : std::uint8_t {
    Struct, Enum, State, Component, Event, Asset, Const, Fn, Command, Task, Behavior, Flow, System
};

struct Decl {
    DeclKind kind;
    bool shared;  // visible outside its file
    bool header;
    bool readonly, pure, external, restarts;
    std::uint32_t file, node;
    std::uint32_t name_start, name_end;  // bytes of the name in its file
    std::string_view name;
    std::string_view section;            // of a header item
    TypeId type;                         // the type it introduces, its value or its result
    std::uint32_t first_member, member_count;  // fields, variants or parameters
    std::uint32_t routine;
};

struct Member {
    std::string_view name;
    TypeId type;
    std::uint32_t file, node;
    bool has_default, is_mut, is_enum_argument;
    std::uint32_t first_payload, payload_count;  // of a variant, into `payloads`
};

enum class EffectKind : std::uint8_t { ReadsSelf, ReadsAny, ReadsHost, WritesSelf, WritesAny, WritesHost, Emits };

struct Effect {
    EffectKind kind;
    std::string_view name;
    std::uint32_t param;  // of a header item: the parameter whose entity it is, or kNoIndex
    std::uint32_t next;
};

// A parameter or local of a routine.
struct Local {
    std::string_view name;
    TypeId type;
    std::uint32_t file, node;
    std::uint32_t start, end;  // bytes of the name
    bool is_mut, is_param, is_state;
};

struct Routine {
    std::uint32_t decl;
    std::uint32_t first_local, local_count;
    std::uint32_t effects;  // head of a list in `effects`, or kNoIndex
    std::uint32_t frame_bytes;
    bool may_return_without_waiting, can_return, has_checkpoint, has_loop;
    std::uint8_t state;  // 0 not analysed, 1 being analysed, 2 done
};

enum class SymbolKind : std::uint8_t { None, Local, Decl, Variant, Field, Builtin, Method };

// What a name stands for; kept per node.
struct Symbol {
    SymbolKind kind;
    std::uint32_t index;  // local slot, declaration, member or builtin
    std::uint32_t extra;  // the enum of a Variant
};

struct SourceInput {
    std::string_view name;
    std::string_view text;
    bool header = false;
};

struct CheckedFile {
    explicit CheckedFile(Allocator allocator) : tree(allocator), types(allocator), symbols(allocator), uses(allocator) {}
    Tree tree;
    std::string_view name;
    bool header = false;
    Vec<TypeId> types;               // per node
    Vec<Symbol> symbols;             // per node
    Vec<std::string_view> uses;      // header sections this script names
};

struct CheckDiagnostic {
    const char* code;
    std::uint32_t file, start, end;
    std::uint32_t declared_file, declared_start, declared_end;  // no related place when the ends are equal
    std::uint32_t message_start, message_length;                // into `strings`
    std::uint32_t fix_start, fix_end, replace_start, replace_length;
    const char* confidence;  // null when there is no fix
    const char* hint;
};

class CheckedModule {
public:
    explicit CheckedModule(Allocator a)
        : allocator(a), files(a), types(a), decls(a), members(a), payloads(a), routines(a), locals(a), effects(a),
          diagnostics(a), strings(a), names(a) {}
    CheckedModule(CheckedModule&&) noexcept = default;
    CheckedModule(const CheckedModule&) = delete;
    CheckedModule& operator=(const CheckedModule&) = delete;
    CheckedModule& operator=(CheckedModule&&) = delete;
    ~CheckedModule();

    bool ok() const { return diagnostics.empty(); }

    Allocator allocator;
    Vec<CheckedFile*> files;
    Vec<Type> types;
    Vec<Decl> decls;
    Vec<Member> members;
    Vec<TypeId> payloads;
    Vec<Routine> routines;
    Vec<Local> locals;
    Vec<Effect> effects;
    Vec<CheckDiagnostic> diagnostics;
    Text strings;
    Text names;  // file names
};

// Always yields a module; what is wrong is in `diagnostics`.
Expected<CheckedModule> check(std::span<const SourceInput> sources, Allocator allocator = default_allocator());

// Agent diagnostics: {"file","ok","errors":[...]}; `file` names the first script.
Expected<Text> check_json(const CheckedModule& module);

// Every behavior, flow, system and fn with its inferred effects and frame size.
Expected<Text> schema_json(const CheckedModule& module);

}  // namespace stone
