// The lossless syntax tree and its parser. Design: D1, D3, D4.
#pragma once

#include <span>

#include "stone/base.hpp"

namespace stone {

enum class Kind : std::uint8_t {
    // Trivia
    Whitespace, Newline, Comment,
    // Tokens
    Ident, Keyword, Int, Float, DurationLit, AngleLit, String, Punct, Unknown, EndOfFile,
    // Lists: their element nodes are what cards edit
    SourceFile, Block, ArmList,
    // Items
    UseItem, LetItem, StructItem, EnumItem, StateItem, FnItem, BehaviorItem, FlowItem, SystemItem,
    Annotation, FieldDecl, VariantDecl, InvariantDecl, MemberList, ParamList, Param, ReturnType, EffectClause,
    RequiresClause, EnsuresClause, Type, GenericArgs,
    // Statements and arms
    LetStmt, AssignStmt, ExprStmt, ReturnStmt, BreakStmt, ContinueStmt, HoldStmt, CheckpointStmt,
    ForStmt, WhileStmt, LoopStmt, MatchArm, RaceArm,
    // Expressions
    LiteralExpr, NameExpr, PathExpr, ParenExpr, ListExpr, StructExpr, StructField, BlockExpr, UnaryExpr,
    BinaryExpr, FieldExpr, CallExpr, IndexExpr, ArgList, MutArg, IfExpr, IfLetExpr, ElseClause, MatchExpr,
    RaceExpr, SyncExpr, WaitExpr, EveryClause, Pattern, ErrorNode,
    // Host headers only
    HostItem, ComponentItem, EventItem, AssetItem, CommandItem, TaskItem
};

struct Token {
    std::uint32_t offset;
    std::uint32_t length;
    Kind kind;
};

struct Node {
    Kind kind;
    std::uint32_t first_child;
    std::uint32_t child_count;
};

// A child reference: a token index, or a node index with the top bit set.
inline constexpr std::uint32_t kNodeBit = 0x8000'0000u;

inline constexpr std::uint32_t kMaxSourceBytes = 16u << 20;
inline constexpr int kMaxNesting = 128;

struct Diagnostic {
    const char* code;             // "S0001"
    std::uint32_t start, end;     // bytes; fix.replace_with replaces exactly this range
    std::uint32_t declared_start, declared_end;  // equal when there is no related place
    std::uint32_t message_start, message_length;  // into Tree::strings
    std::uint32_t replace_start, replace_length;  // into Tree::strings
    const char* confidence;       // "certain" or "likely"; null when there is no fix
    const char* hint;             // set when there is no fix
};

struct Tree {
    explicit Tree(Allocator allocator = default_allocator())
        : text(allocator), tokens(allocator), nodes(allocator), children(allocator), diagnostics(allocator),
          strings(allocator) {}

    Text text;  // the source, followed by the text of edit fragments
    Vec<Token> tokens;
    Vec<Node> nodes;
    Vec<std::uint32_t> children;
    Vec<Diagnostic> diagnostics;
    Text strings;
    std::uint32_t source_length = 0;
    std::uint32_t root = 0;

    bool has_errors() const { return !diagnostics.empty(); }
    std::string_view source() const { return {text.data(), source_length}; }
    std::string_view token_text(const Token& token) const { return {text.data() + token.offset, token.length}; }
    std::span<const std::uint32_t> children_of(std::uint32_t node) const {
        return {children.data() + nodes[node].first_child, nodes[node].child_count};
    }
};

// Always yields a tree; syntax errors are in tree.diagnostics.
Expected<Tree> parse(std::string_view source, Allocator allocator = default_allocator());

// A host header: `host name` sections of declarations without bodies.
Expected<Tree> parse_header(std::string_view source, Allocator allocator = default_allocator());

// Compact JSON for coding agents (see the stone-syntax spec).
Expected<Text> diagnostics_json(const Tree& tree, std::string_view file_name);

// True when both trees hold the same nodes and tokens, ignoring trivia and separating commas.
bool same_shape(const Tree& a, const Tree& b);

}  // namespace stone
