// Recursive descent. Design: D1 (arena), D3 (newlines), D4 (one error per block).
#include "parser.hpp"

#include "lexer.hpp"
#include "text.hpp"

namespace stone {
namespace {

constexpr const char* kUnexpected = "S0001";
constexpr const char* kExpected = "S0002";
constexpr const char* kUnclosed = "S0003";
constexpr const char* kBadString = "S0004";
constexpr const char* kBadCharacter = "S0005";
constexpr const char* kBadNumber = "S0006";
constexpr const char* kTooDeep = "S0007";
constexpr const char* kMisplacedWait = "S0009";
constexpr const char* kChain = "S0010";
constexpr const char* kBlockComment = "S0011";
constexpr const char* kPub = "S0012";
constexpr const char* kConst = "S0101";
constexpr const char* kSemicolon = "S0102";
constexpr const char* kAs = "S0103";
constexpr const char* kRefMut = "S0104";
constexpr const char* kQuestion = "S0105";
constexpr const char* kRef = "S0106";
constexpr const char* kCertain = "certain";
constexpr const char* kLikely = "likely";

enum Level { kRange, kOr, kAnd, kCompare, kAdd, kMultiply, kLevels };

struct Parser {
    Tree& tree;
    Vec<std::uint32_t> pending;  // children of the nodes still open
    std::uint32_t pos;           // next token not yet in the tree
    std::uint32_t end;           // the EndOfFile token
    int group_depth = 0;         // inside ( or [, where newlines do not end statements
    int nesting = 0;
    bool no_struct = false;      // in a condition, `Name {` opens a block
    bool block_failed = false;   // this block already has its primary error
    bool eof_reported = false;
    bool aborted = false;        // out of memory or too deep: everything looks like the end
    bool header = false;         // host header file
    bool oom = false;

    Parser(Tree& t, std::uint32_t first_token)
        : tree(t), pending(t.tokens.allocator()), pos(first_token), end(static_cast<std::uint32_t>(t.tokens.size() - 1)) {}

    // ---- tokens ----

    static bool is_trivia(Kind k) { return k == Kind::Whitespace || k == Kind::Newline || k == Kind::Comment; }

    struct Look {
        std::uint32_t index;
        bool newline_before;
    };
    Look look(std::uint32_t from) const {
        Look l{from, false};
        while (l.index < end && is_trivia(tree.tokens[l.index].kind)) {
            if (tree.tokens[l.index].kind == Kind::Newline) l.newline_before = true;
            ++l.index;
        }
        if (aborted) l.index = end;
        return l;
    }
    Look peek() const { return look(pos); }
    Look peek_second() const {
        const Look first = peek();
        return first.index >= end ? first : look(first.index + 1);
    }
    const Token& token(std::uint32_t i) const { return tree.tokens[i]; }
    std::string_view text(std::uint32_t i) const { return tree.token_text(tree.tokens[i]); }
    std::string_view current() const { return text(peek().index); }
    Kind kind() const { return token(peek().index).kind; }
    bool newline_before() const { return peek().newline_before; }
    bool at_end() const { return peek().index >= end; }
    // Punctuation or keyword with this text.
    bool is(std::uint32_t i, std::string_view t) const {
        const Kind k = token(i).kind;
        return (k == Kind::Punct || k == Kind::Keyword) && text(i) == t;
    }
    bool at(std::string_view t) const { return !at_end() && is(peek().index, t); }
    bool at_word(std::string_view t) const { return !at_end() && kind() == Kind::Ident && current() == t; }
    bool at_name() const { return !at_end() && kind() == Kind::Ident; }
    bool same_line() const { return group_depth > 0 || !newline_before(); }

    // ---- tree ----

    void push(std::uint32_t child) {
        if (!pending.push(child)) oom = aborted = true;
    }
    void flush_trivia() {
        const std::uint32_t next = look(pos).index;
        const std::uint32_t stop = aborted ? pos : next;
        for (; pos < stop; ++pos) {
            const std::string_view t = text(pos);
            if (token(pos).kind == Kind::Comment && t.substr(0, 2) == "/*")
                error(kBlockComment, token(pos).offset, token(pos).offset + token(pos).length, "only `//` comments exist",
                      nullptr, "rewrite this as `//` lines");
            push(pos);
        }
    }
    void bump() {
        if (at_end()) return;
        flush_trivia();
        push(pos++);
    }
    // Where a node that starts at the next token begins in `pending`.
    std::size_t start() {
        flush_trivia();
        return pending.size();
    }
    std::uint32_t finish(Kind k, std::size_t mark) {
        if (mark > pending.size()) mark = pending.size();
        const Node node{k, static_cast<std::uint32_t>(tree.children.size()), static_cast<std::uint32_t>(pending.size() - mark)};
        if (!tree.children.append(pending.data() + mark, pending.size() - mark)) oom = aborted = true;
        const auto index = static_cast<std::uint32_t>(tree.nodes.size());
        if (!tree.nodes.push(node)) oom = aborted = true;
        pending.truncate(mark);
        push(index | kNodeBit);
        return index;
    }

    // ---- diagnostics ----

    struct Span {
        std::uint32_t start, end;
    };
    Span here() const {
        const Token& t = token(peek().index);
        return {t.offset, t.offset + t.length};
    }
    std::uint32_t intern(std::string_view a, std::string_view b = {}, std::string_view c = {}) {
        const auto at_offset = static_cast<std::uint32_t>(tree.strings.size());
        TextOut out{tree.strings};
        out.put(a), out.put(b), out.put(c);
        if (out.failed) oom = aborted = true;
        return at_offset;
    }
    void add(const Diagnostic& d) {
        if (!tree.diagnostics.push(d)) oom = aborted = true;
    }
    // Returns whether this is the block's primary error and was recorded.
    bool claim(std::uint32_t at_offset) {
        if (aborted || block_failed) return false;
        if (at_offset >= token(end).offset) {
            if (eof_reported) return false;
            eof_reported = true;
        }
        block_failed = true;
        return true;
    }
    void record(const char* code, std::uint32_t from, std::uint32_t to, std::string_view message_a,
                std::string_view message_b, std::string_view message_c, const char* replacement_text,
                std::string_view replacement, const char* confidence, const char* hint, Span declared = {0, 0}) {
        Diagnostic d{};
        d.code = code;
        d.start = from;
        d.end = to;
        d.declared_start = declared.start;
        d.declared_end = declared.end;
        d.message_start = intern(message_a, message_b, message_c);
        d.message_length = static_cast<std::uint32_t>(tree.strings.size()) - d.message_start;
        if (replacement_text != nullptr) {
            d.replace_start = intern(replacement);
            d.replace_length = static_cast<std::uint32_t>(tree.strings.size()) - d.replace_start;
        }
        d.confidence = confidence;
        d.hint = hint;
        add(d);
    }
    void error(const char* code, std::uint32_t from, std::uint32_t to, std::string_view message, const char* replacement,
               const char* hint, const char* confidence = kCertain) {
        if (!claim(from)) return;
        record(code, from, to, message, {}, {}, replacement, replacement == nullptr ? "" : replacement,
               replacement == nullptr ? nullptr : confidence, hint);
    }
    // Something else was needed at the next token. Lexical errors explain themselves.
    void unexpected(const char* code, std::string_view message_a, std::string_view message_b = {},
                    std::string_view message_c = {}, const char* hint = "correct the line this points at") {
        const Span s = here();
        if (!at_end() && kind() == Kind::Unknown) return lexical();
        if (!claim(s.start)) return;
        record(code, s.start, s.end, message_a, message_b, message_c, nullptr, "", nullptr, hint);
    }
    void lexical() {
        const Span s = here();
        const std::string_view t = current();
        if (t[0] == '"') error(kBadString, s.start, s.end, "this string is not closed, not valid UTF-8 or has an unknown escape", nullptr,
                  "close it on the same line; the escapes are \\\" \\\\ \\n \\t");
        else if (t[0] >= '0' && t[0] <= '9') error(kBadNumber, s.start, s.end, "unknown number suffix", nullptr, "suffixes are ms, s, min and deg");
        else error(kBadCharacter, s.start, s.end, "this character is not Stone", nullptr, "remove it");
    }
    bool expect(std::string_view punct) {
        if (at(punct)) {
            bump();
            return true;
        }
        unexpected(kExpected, "expected `", punct, "`");
        return false;
    }
    bool close(std::string_view punct, Span opener) {
        if (at(punct)) {
            bump();
            return true;
        }
        const Span s = here();
        if (!at_end() && kind() == Kind::Unknown) lexical();
        else if (claim(s.start))
            record(kUnclosed, s.start, s.end, "expected `", punct, "` to close this", nullptr, "", nullptr,
                   "close what `declared_at` opens", opener);
        return false;
    }

    // ---- limits and recovery ----

    struct Depth {
        Parser& p;
        bool ok;
        explicit Depth(Parser& parser) : p(parser), ok(++parser.nesting <= kMaxNesting) {
            if (ok || p.aborted) return;
            const Span s = p.here();
            p.block_failed = false;
            p.error(kTooDeep, s.start, s.end, "nested too deeply", nullptr, "split this into functions");
            p.aborted = true;
        }
        ~Depth() { --p.nesting; }
    };

    bool at_item_keyword() const {
        for (std::string_view k : {"use", "let", "struct", "enum", "state", "fn", "behavior", "flow", "system", "pub"})
            if (at(k)) return true;
        return at("@");
    }
    bool in_first_column() const {
        const std::uint32_t offset = here().start;
        return offset == 0 || tree.text[offset - 1] == '\n';
    }
    // Skips what is left of a broken line, with any brackets it opened.
    void skip_line() {
        int depth = 0;
        while (!at_end()) {
            if (depth == 0 && (newline_before() || at("}"))) return;
            if (at("{") || at("(") || at("[")) ++depth;
            else if ((at("}") || at(")") || at("]")) && depth > 0) --depth;
            bump();
        }
    }

    // `;` is consumed wherever a line may end.
    bool semicolon() {
        if (!at(";")) return false;
        const Span s = here();
        const Look after = peek_second();
        const bool more_on_line = after.index < end && !after.newline_before && !is(after.index, "}") && !is(after.index, ";");
        error(kSemicolon, s.start, s.end, "`;` is not Stone; a newline ends a statement", more_on_line ? "\n" : "", nullptr);
        bump();
        return true;
    }
    // After a statement or item: a newline, the closing brace or the end.
    void end_of_line() {
        bool had_semicolon = false;
        while (semicolon()) had_semicolon = true;
        if (had_semicolon || at_end() || newline_before() || at("}")) return;
        unexpected(kExpected, "expected a new line before `", current(), "`");
        skip_line();
    }

    // ---- items ----

    bool at_const() const {
        if (!at_word("const")) return false;
        const Look after = peek_second();
        return after.index < end && token(after.index).kind == Kind::Ident;
    }
    void const_habit() {
        const Span s = here();
        error(kConst, s.start, s.end, "`const` is not Stone; use `let`", "let", nullptr);
        bump();
    }

    void items() {
        while (!at_end()) {
            block_failed = false;
            if (at("}")) {
                unexpected(kUnexpected, "this `}` closes nothing");
                bump();
                continue;
            }
            if (semicolon()) continue;
            const std::uint32_t before = peek().index;
            if (header ? header_item() : item()) {
                end_of_line();
                continue;
            }
            if (peek().index == before) bump();
            while (!at_end() && !(newline_before() && (at_item_keyword() || at_const() || at_header_word()) && in_first_column()))
                bump();
        }
    }

    bool item() {
        const std::size_t mark = start();
        annotations();
        if (at("pub")) {
            const Span s = here();
            const Look after = peek_second();
            if (after.index >= end || !is(after.index, "fn"))
                error(kPub, s.start, after.index < end ? token(after.index).offset : s.end, "only `fn` can be `pub`", "",
                      nullptr, kLikely);
            bump();
        }
        if (at_const()) {
            const_habit();
            return let_item(mark, false);
        }
        if (at("let")) return let_item(mark, true);
        if (at("use")) {
            bump();
            while (name() && at(",")) bump();
            finish(Kind::UseItem, mark);
            return true;
        }
        if (at("struct")) return declaration(mark, Kind::StructItem);
        if (at("enum")) return declaration(mark, Kind::EnumItem);
        if (at("state")) return declaration(mark, Kind::StateItem);
        if (at("fn")) return routine(mark, Kind::FnItem);
        if (at("behavior")) return routine(mark, Kind::BehaviorItem);
        if (at("flow")) return routine(mark, Kind::FlowItem);
        if (at("system")) return routine(mark, Kind::SystemItem);
        unexpected(kExpected, "expected an item", "", "",
                   "items start with use, let, struct, enum, state, fn, behavior, flow or system");
        return false;
    }

    bool at_header_word() const {
        if (!header) return false;
        for (std::string_view k : {"host", "component", "event", "asset", "command", "task"})
            if (at_word(k)) return true;
        return false;
    }

    bool header_item() {
        const std::size_t mark = start();
        annotations();
        if (at_word("host")) {
            bump();
            const bool ok = name();
            finish(Kind::HostItem, mark);
            return ok;
        }
        if (at_word("component") || at_word("asset")) {
            const bool asset = at_word("asset");
            bump();
            const bool ok = name() && member_list(Kind::StructItem);
            if (ok && !asset && same_line() && at_word("readonly")) bump();
            while (ok && asset && same_line() && at("requires")) condition_clause(Kind::RequiresClause);
            finish(asset ? Kind::AssetItem : Kind::ComponentItem, mark);
            return ok;
        }
        if (at("enum")) return declaration(mark, Kind::EnumItem);
        if (at("let")) return let_item(mark, true);
        if (at_word("event")) {
            bump();
            const bool ok = name() && param_list();
            finish(Kind::EventItem, mark);
            return ok;
        }
        if (at("fn")) return signature(mark, Kind::FnItem);
        if (at_word("command")) return signature(mark, Kind::CommandItem);
        if (at_word("task")) return signature(mark, Kind::TaskItem);
        unexpected(kExpected, "expected a header item", "", "",
                   "headers hold host, component, enum, event, asset, let, fn, command and task");
        return false;
    }

    // `name(params) -> type`, then effects and modifiers in any order on the same line.
    bool signature(std::size_t mark, Kind k) {
        bump();
        bool ok = name() && param_list();
        if (ok && at("->") && same_line()) {
            const std::size_t result = start();
            bump();
            ok = type();
            finish(Kind::ReturnType, result);
        }
        while (ok && !at_end() && same_line()) {
            if (at("reads") || at("writes") || at("emits")) ok = effect_clause();
            else if (at_word("pure") || at_word("external") || at_word("restarts")) bump();
            else if (at("requires")) ok = condition_clause(Kind::RequiresClause);
            else break;
        }
        finish(k, mark);
        return ok;
    }

    bool param_list() {
        const std::size_t list = start();
        const Span opener = here();
        if (!expect("(")) return false;
        ++group_depth;
        while (!at_end() && !at(")")) {
            if (!param()) break;
            if (!at(",")) break;
            bump();
        }
        --group_depth;
        const bool ok = close(")", opener);
        finish(Kind::ParamList, list);
        return ok;
    }

    bool name() {
        if (at_name()) {
            bump();
            return true;
        }
        unexpected(kExpected, "expected a name");
        return false;
    }

    bool let_item(std::size_t mark, bool keyword) {
        if (keyword) bump();
        bool ok = name();
        if (ok && at(":")) {
            bump();
            ok = type();
        }
        ok = ok && expect("=");
        if (ok) expression();
        finish(Kind::LetItem, mark);
        return ok;
    }

    bool declaration(std::size_t mark, Kind k) {
        bump();
        const bool ok = name() && member_list(k);
        finish(k, mark);
        return ok;
    }

    // `{` members separated by commas or newlines `}`
    bool member_list(Kind owner) {
        const std::size_t mark = start();
        const Span opener = here();
        if (!expect("{")) return false;
        const int group = std::exchange(group_depth, 0);
        const bool failed = std::exchange(block_failed, false);
        while (!at_end() && !at("}") && !at_new_item()) {
            const std::uint32_t before = peek().index;
            if (owner == Kind::StructExpr) struct_field();
            else member(owner);
            bool separated = false;
            if (at(",")) bump(), separated = true;
            while (semicolon()) separated = true;
            if (!separated && !at("}") && !at_end() && !newline_before()) {
                unexpected(kExpected, "expected `,` or a new line");
                skip_line();
            }
            if (peek().index == before) bump();
        }
        const bool closed = close("}", opener);
        finish(Kind::MemberList, mark);
        group_depth = group;
        block_failed = failed;
        return closed;
    }

    void member(Kind owner) {
        const std::size_t mark = start();
        annotations();
        if (owner == Kind::StateItem && at("invariant")) {
            bump();
            expression();
            finish(Kind::InvariantDecl, mark);
            return;
        }
        if (!name()) return skip_line();
        if (owner == Kind::EnumItem) {
            if (at("(")) {
                const Span opener = here();
                bump();
                ++group_depth;
                while (!at_end() && !at(")")) {
                    if (!type()) break;
                    if (!at(",")) break;
                    bump();
                }
                --group_depth;
                close(")", opener);
            }
            finish(Kind::VariantDecl, mark);
            return;
        }
        if (expect(":") && type() && at("=")) {
            bump();
            expression();
        }
        finish(Kind::FieldDecl, mark);
    }

    void struct_field() {
        const std::size_t mark = start();
        if (!name()) return skip_line();
        if (expect(":")) expression();
        finish(Kind::StructField, mark);
    }

    bool type() {
        Depth depth(*this);
        if (!depth.ok) return false;
        const std::size_t mark = start();
        if (!name()) return false;
        while (at("::")) {
            bump();
            if (!name()) return false;
        }
        if (at("<")) {
            const std::size_t args = start();
            const Span opener = here();
            bump();
            while (!at_end()) {
                if (kind() == Kind::Int) bump();
                else if (!type()) return false;
                if (!at(",")) break;
                bump();
            }
            const bool closed = close(">", opener);
            finish(Kind::GenericArgs, args);
            if (!closed) return false;
        }
        finish(Kind::Type, mark);
        return true;
    }

    // `name: type`, `mut name: type`, and the Rust spelling `name: &mut type`.
    bool param() {
        const std::size_t mark = start();
        if (at("mut")) bump();
        if (at("&") && peek_second().index < end && is(peek_second().index, "self")) {
            const Span s = here();
            error(kRef, s.start, s.end, "`&` is not Stone", nullptr, "a behavior has `self` without a parameter");
            bump(), bump();
            return true;
        }
        const Span first = here();
        if (!name() || !expect(":")) return false;
        if (at("&")) {
            const Span amp = here();
            bump();
            if (at("mut")) {
                const Span mut = here();
                if (claim(first.start)) rewrite_param(first, mut.end);
                bump();
            } else {
                error(kRef, amp.start, amp.end, "`&` is not Stone", "", nullptr, kLikely);
            }
        }
        if (header && at("enum")) {  // `options: enum E` names the enum the caller passes
            const std::size_t variable = start();
            bump();
            if (!name()) return false;
            finish(Kind::Type, variable);
        } else if (!type()) {
            return false;
        }
        finish(Kind::Param, mark);
        return true;
    }
    void rewrite_param(Span first, std::uint32_t mut_end) {
        Text replacement(tree.text.allocator());
        TextOut out{replacement};
        out.put("mut "), out.put(std::string_view(tree.text.data() + first.start, first.end - first.start)), out.put(':');
        if (out.failed) {
            oom = aborted = true;
            return;
        }
        record(kRefMut, first.start, mut_end, "`&mut T` is not Stone; write `mut name: T`", {}, {}, "", view(replacement),
               kCertain, nullptr);
    }

    bool routine(std::size_t mark, Kind k) {
        bump();
        bool ok = name() && param_list();
        if (ok && at("->")) {
            const std::size_t result = start();
            bump();
            ok = type();
            finish(Kind::ReturnType, result);
        }
        while (ok) {
            if (at("reads") || at("writes") || at("emits")) ok = effect_clause();
            else if (at("requires")) ok = condition_clause(Kind::RequiresClause);
            else if (at("ensures")) ok = condition_clause(Kind::EnsuresClause);
            else break;
        }
        ok = ok && block();
        finish(k, mark);
        return ok;
    }

    bool effect_clause() {
        const std::size_t mark = start();
        bump();
        const Span opener = here();
        if (!expect("(")) return false;
        ++group_depth;
        while (!at_end() && !at(")")) {
            const std::size_t path = start();
            if (at("self")) bump();
            else if (!name()) break;
            while (at(".")) {
                bump();
                if (!name()) break;
            }
            finish(Kind::PathExpr, path);
            if (!at(",")) break;
            bump();
        }
        --group_depth;
        const bool ok = close(")", opener);
        finish(Kind::EffectClause, mark);
        return ok;
    }

    bool condition_clause(Kind k) {
        const std::size_t mark = start();
        bump();
        condition();
        finish(k, mark);
        return true;
    }

    void annotations() {
        while (at("@")) {
            annotation();
        }
    }
    void annotation() {
        const std::size_t mark = start();
        bump();
        if (name() && at("(") && same_line()) {
            const Span opener = here();
            bump();
            ++group_depth;
            while (!at_end() && !at(")")) {
                const std::uint32_t before = peek().index;
                const Look after = peek_second();
                if (at_name() && after.index < end && is(after.index, ":")) bump(), bump();
                expression();
                if (!at(",")) break;
                bump();
                if (peek().index == before) break;
            }
            --group_depth;
            close(")", opener);
        }
        finish(Kind::Annotation, mark);
    }

    // ---- statements ----

    bool block() {
        Depth depth(*this);
        if (!depth.ok) return false;
        const std::size_t mark = start();
        const Span opener = here();
        if (!expect("{")) return false;
        const int group = std::exchange(group_depth, 0);
        const bool structs = std::exchange(no_struct, false);
        const bool failed = std::exchange(block_failed, false);
        statements();
        const bool closed = close("}", opener);
        finish(Kind::Block, mark);
        group_depth = group;
        no_struct = structs;
        block_failed = failed;
        return closed;
    }

    bool at_new_item() const {
        return newline_before() && in_first_column() &&
               (at("fn") || at("behavior") || at("flow") || at("system") || at("state") || at("enum") || at("struct") || at("use"));
    }

    void statements() {
        while (!at_end() && !at("}") && !at_new_item()) {
            if (semicolon()) continue;
            const std::uint32_t before = peek().index;
            statement();
            end_of_line();
            if (peek().index == before) {
                bump();
                skip_line();
            }
        }
    }

    static bool is_place(Kind k) { return k == Kind::NameExpr || k == Kind::PathExpr || k == Kind::FieldExpr || k == Kind::IndexExpr; }
    bool at_assign() const { return (at("=") || at("+=") || at("-=") || at("*=") || at("/=")) && same_line(); }
    bool node_is_place(std::size_t mark) const {
        if (pending.size() != mark + 1 || (pending[mark] & kNodeBit) == 0) return false;
        return is_place(tree.nodes[pending[mark] & ~kNodeBit].kind);
    }

    void statement() {
        const std::size_t mark = start();
        annotations();
        if (at("let") || at_const()) {
            if (at("let")) bump();
            else const_habit();
            if (at("mut")) bump();
            if (name() && at(":")) {
                bump();
                type();
            }
            if (expect("=")) value();
            finish(Kind::LetStmt, mark);
        } else if (at("return")) {
            return_statement(mark);
        } else if (at("break") || at("continue")) {
            const Kind k = at("break") ? Kind::BreakStmt : Kind::ContinueStmt;
            bump();
            finish(k, mark);
        } else if (at("hold")) {
            bump();
            const std::size_t place = start();
            postfix();
            if (!node_is_place(place)) unexpected(kExpected, "expected a field to hold, then `=`");
            else if (expect("=")) value();
            finish(Kind::HoldStmt, mark);
        } else if (at("checkpoint")) {
            bump();
            name();
            finish(Kind::CheckpointStmt, mark);
        } else if (at("for")) {
            bump();
            if (name() && expect("in")) condition();
            block();
            finish(Kind::ForStmt, mark);
        } else if (at("while")) {
            bump();
            condition();
            block();
            finish(Kind::WhileStmt, mark);
        } else {
            expression_or_assignment(mark);
        }
    }

    void return_statement(std::size_t mark) {
        bump();
        if (!at_end() && same_line() && !at("}") && !at(",") && !at(";")) value();
        finish(Kind::ReturnStmt, mark);
    }

    void expression_or_assignment(std::size_t mark) {
        const std::size_t target = start();
        value();
        if (at_assign()) {
            if (!node_is_place(target)) unexpected(kExpected, "only a name, field or index can be assigned");
            bump();
            value();
            finish(Kind::AssignStmt, mark);
        } else {
            finish(Kind::ExprStmt, mark);
        }
    }

    // ---- expressions ----

    // Statement, right-hand side, arm, subject and sole argument: where `wait` may stand.
    void value() {
        if (at("wait")) wait();
        else expression();
    }

    void condition() {
        const bool structs = std::exchange(no_struct, true);
        expression();
        no_struct = structs;
    }

    void expression() { binary(kRange); }

    // The precedence of the operator at the next token, or kLevels when there is none.
    int operator_level() const {
        if (at_end() || kind() != Kind::Punct || !same_line()) return kLevels;
        const std::string_view op = current();
        if (op == "..") return kRange;
        if (op == "||") return kOr;
        if (op == "&&") return kAnd;
        if (op == "==" || op == "!=" || op == "<" || op == "<=" || op == ">" || op == ">=") return kCompare;
        if (op == "+" || op == "-") return kAdd;
        if (op == "*" || op == "/" || op == "%") return kMultiply;
        return kLevels;
    }

    // Precedence climbing with one flat node per level: long chains stay shallow, and so does the stack.
    void binary(int lowest) {
        const std::size_t mark = start();
        unary();
        for (;;) {
            const int level = operator_level();
            if (level == kLevels || level < lowest) return;
            for (int operators = 0; operator_level() == level; ++operators) {
                if (operators > 0 && (level == kCompare || level == kRange))
                    unexpected(kChain, "comparisons and ranges do not chain", "", "", "use parentheses or `&&`");
                bump();
                binary(level + 1);
            }
            finish(Kind::BinaryExpr, mark);
        }
    }

    void unary() {
        if (at("!") || at("-")) {
            Depth depth(*this);
            if (!depth.ok) return;
            const std::size_t mark = start();
            bump();
            unary();
            finish(Kind::UnaryExpr, mark);
            return;
        }
        if (at("&") || at("&&")) {
            reference();
            Depth depth(*this);
            if (depth.ok) unary();
            return;
        }
        postfix();
    }

    // `&x` and `&mut x` outside an argument, where `mut` has no place.
    void reference() {
        const Span s = here();
        const Look after = peek_second();
        if (after.index < end && is(after.index, "mut"))
            error(kRefMut, s.start, s.end, "`&mut` is not Stone", nullptr, "assignment copies; write `mut x` only at a call");
        else error(kRef, s.start, s.end, "`&` is not Stone", "", nullptr, kLikely);
        bump();
        if (at("mut")) bump();
    }

    void postfix() {
        const std::size_t mark = start();
        const std::uint32_t first = here().start;
        const bool number_literal = !at_end() && (kind() == Kind::Int || kind() == Kind::Float);
        primary();
        const int outer = nesting;
        std::uint32_t steps = 0;
        while (same_line()) {
            if (!at(".") && !at("(") && !at("[") && !at("?") && !at_word("as")) break;
            Depth depth(*this);
            if (!depth.ok) break;
            ++nesting;  // a chain deepens the tree; keep it counted until the chain ends
            if (at(".")) {
                bump();
                if (!name()) break;
                finish(Kind::FieldExpr, mark);
            } else if (at("(")) {
                arguments();
                finish(Kind::CallExpr, mark);
            } else if (at("[")) {
                const Span opener = here();
                bump();
                const bool structs = std::exchange(no_struct, false);
                ++group_depth;
                expression();
                --group_depth;
                no_struct = structs;
                close("]", opener);
                finish(Kind::IndexExpr, mark);
            } else if (at("?")) {
                const Span s = here();
                error(kQuestion, s.start, s.end, "`?` is not Stone", nullptr, "`match` the Result and handle `Ok` and `Err`");
                bump();
            } else {
                cast(first, number_literal && steps == 0);
            }
            ++steps;
        }
        nesting = outer;
    }

    // `x as T` becomes `T(x)`.
    void cast(std::uint32_t first, bool number_literal) {
        const Span keyword = here();
        std::uint32_t operand_end = keyword.start;
        while (operand_end > first && (tree.text[operand_end - 1] == ' ' || tree.text[operand_end - 1] == '\t')) --operand_end;
        bump();
        if (!at_name()) return unexpected(kExpected, "expected a type after `as`");
        const Span target = here();
        const std::string_view type_name = current();
        const bool certain = number_literal && (type_name == "f32" || type_name == "u32" || type_name == "i32");
        if (claim(keyword.start)) {
            Text replacement(tree.text.allocator());
            TextOut out{replacement};
            out.put(type_name), out.put('('), out.put(std::string_view(tree.text.data() + first, operand_end - first)), out.put(')');
            if (out.failed) {
                oom = aborted = true;
                return;
            }
            record(kAs, first, target.end, "`as` is not Stone; convert with a call", {}, {}, "", view(replacement),
                   certain ? kCertain : kLikely, nullptr);
        }
        bump();
    }

    void arguments() {
        const std::size_t mark = start();
        const Span opener = here();
        bump();
        ++group_depth;
        const bool structs = std::exchange(no_struct, false);
        int count = 0;
        while (!at_end() && !at(")")) {
            const std::uint32_t before = peek().index;
            if (at("&")) reference_argument();
            else if (at("mut")) {
                const std::size_t mut = start();
                bump();
                expression();
                finish(Kind::MutArg, mut);
            } else if (at("wait")) {
                const Span s = here();
                wait();
                if (count != 0 || !at(")"))
                    error(kMisplacedWait, s.start, s.end, "`wait` may only be the sole argument of a variant", nullptr,
                          "`let` the result first");
            } else {
                expression();
            }
            ++count;
            if (!at(",")) break;
            bump();
            if (peek().index == before) break;
        }
        --group_depth;
        no_struct = structs;
        close(")", opener);
        finish(Kind::ArgList, mark);
    }
    // `&mut x` in an argument keeps the `mut x` shape so later checks see it.
    void reference_argument() {
        const Span s = here();
        const Look after = peek_second();
        const bool mutable_reference = after.index < end && is(after.index, "mut");
        if (mutable_reference) error(kRefMut, s.start, s.end, "`&mut` is not Stone; write `mut`", "", nullptr);
        else error(kRef, s.start, s.end, "`&` is not Stone", "", nullptr, kLikely);
        bump();
        const std::size_t mut = start();
        if (mutable_reference) bump();
        expression();
        if (mutable_reference) finish(Kind::MutArg, mut);
    }

    void primary() {
        const std::size_t mark = start();
        if (at_end()) return unexpected(kExpected, "expected an expression");
        const Kind k = kind();
        if (k == Kind::Int || k == Kind::Float || k == Kind::DurationLit || k == Kind::AngleLit || k == Kind::String ||
            at("true") || at("false")) {
            bump();
            finish(Kind::LiteralExpr, mark);
        } else if (at("self")) {
            bump();
            finish(Kind::NameExpr, mark);
        } else if (k == Kind::Ident) {
            path(mark);
        } else if (at("(") || at("[")) {
            group(mark);
        } else if (at("{")) {
            block();
        } else if (at("if")) {
            if_expression();
        } else if (at("match")) {
            match_expression();
        } else if (at("race") || at("sync")) {
            const bool race = at("race");
            bump();
            arm_list(Kind::RaceArm);
            finish(race ? Kind::RaceExpr : Kind::SyncExpr, mark);
        } else if (at("loop")) {
            bump();
            block();
            finish(Kind::LoopStmt, mark);
        } else if (at("wait")) {
            const Span s = here();
            error(kMisplacedWait, s.start, s.end, "`wait` cannot be part of a larger expression", nullptr,
                  "`let` the result first");
            wait();
        } else if (at(".")) {
            unexpected(kUnexpected, "a line cannot start with `.`", "", "", "end the previous line with the operator instead");
        } else {
            unexpected(kExpected, "expected an expression");
            if (!at("}") && !at(")") && !at("]") && !at(",") && !newline_before()) bump();
            finish(Kind::ErrorNode, mark);
        }
    }

    // Whether the `{` at the next token starts with `name:`.
    bool fields_follow() const {
        const Look first = look(peek().index + 1);
        if (first.index >= end || token(first.index).kind != Kind::Ident) return false;
        const Look colon = look(first.index + 1);
        return colon.index < end && is(colon.index, ":");
    }

    void path(std::size_t mark) {
        bump();
        bool qualified = false;
        while (at("::") && same_line()) {
            bump();
            if (!name()) break;
            qualified = true;
        }
        const Kind k = qualified ? Kind::PathExpr : Kind::NameExpr;
        // `Name { field:` can only be a struct literal: read it as one, so that one mistake stays one error
        const bool misplaced = no_struct && at("{") && same_line() && fields_follow();
        if (misplaced) unexpected(kExpected, "a struct literal here needs parentheses", {}, {}, "wrap it in `(` `)`");
        if ((no_struct && !misplaced) || !at("{") || !same_line()) {
            finish(k, mark);
            return;
        }
        Depth depth(*this);
        if (!depth.ok) return;
        finish(k, mark);
        member_list(Kind::StructExpr);
        finish(Kind::StructExpr, mark);
    }

    void group(std::size_t mark) {
        Depth depth(*this);
        if (!depth.ok) return;
        const bool list = at("[");
        const std::string_view closer = list ? "]" : ")";
        const Span opener = here();
        bump();
        ++group_depth;
        const bool structs = std::exchange(no_struct, false);
        if (list) {
            while (!at_end() && !at("]")) {
                const std::uint32_t before = peek().index;
                expression();
                if (!at(",")) break;
                bump();
                if (peek().index == before) break;
            }
        } else {
            expression();
        }
        --group_depth;
        no_struct = structs;
        close(closer, opener);
        finish(list ? Kind::ListExpr : Kind::ParenExpr, mark);
    }

    // The subject of `if` and `match`, where `wait` is allowed.
    void subject() {
        const bool structs = std::exchange(no_struct, true);
        value();
        no_struct = structs;
    }

    void if_expression() {
        Depth depth(*this);
        if (!depth.ok) return;
        const std::size_t mark = start();
        bump();
        Kind k = Kind::IfExpr;
        if (at("let")) {
            k = Kind::IfLetExpr;
            bump();
            pattern();
            if (expect("=")) subject();
        } else {
            subject();
        }
        block();
        if (at("else")) {
            const std::size_t other = start();
            bump();
            if (at("if")) if_expression();
            else block();
            finish(Kind::ElseClause, other);
        }
        finish(k, mark);
    }

    void match_expression() {
        const std::size_t mark = start();
        bump();
        subject();
        arm_list(Kind::MatchArm);
        finish(Kind::MatchExpr, mark);
    }

    void arm_list(Kind arm_kind) {
        Depth depth(*this);
        if (!depth.ok) return;
        const std::size_t mark = start();
        const Span opener = here();
        if (!expect("{")) return;
        const int group = std::exchange(group_depth, 0);
        const bool structs = std::exchange(no_struct, false);
        const bool failed = std::exchange(block_failed, false);
        arms(arm_kind);
        close("}", opener);
        finish(Kind::ArmList, mark);
        group_depth = group;
        no_struct = structs;
        block_failed = failed;
    }

    void arms(Kind arm_kind) {
        while (!at_end() && !at("}") && !at_new_item()) {
            const std::uint32_t before = peek().index;
            arm(arm_kind);
            bool separated = false;
            if (at(",")) bump(), separated = true;
            while (semicolon()) separated = true;
            if (!separated && !at("}") && !at_end() && !newline_before()) {
                unexpected(kExpected, "expected `,` or a new line");
                skip_line();
            }
            if (peek().index == before) {
                bump();
                skip_line();
            }
        }
    }

    void arm(Kind arm_kind) {
        const std::size_t mark = start();
        annotations();
        if (arm_kind == Kind::MatchArm) pattern();
        else if (!name()) return skip_line();
        if (!expect("=>")) return skip_line();
        if (at("{")) block();
        else if (at("return")) return_statement(start());
        else if (at("break") || at("continue")) {
            const std::size_t jump = start();
            const Kind k = at("break") ? Kind::BreakStmt : Kind::ContinueStmt;
            bump();
            finish(k, jump);
        } else {
            const std::size_t body = start();
            value();
            if (at_assign()) {
                if (!node_is_place(body)) unexpected(kExpected, "only a name, field or index can be assigned");
                bump();
                value();
                finish(Kind::AssignStmt, body);
            }
        }
        finish(arm_kind, mark);
    }

    void pattern() {
        Depth depth(*this);
        if (!depth.ok) return;
        const std::size_t mark = start();
        const Kind k = at_end() ? Kind::EndOfFile : kind();
        if (at("-")) {
            bump();
            if (!at_end() && (kind() == Kind::Int || kind() == Kind::Float)) bump();
            else unexpected(kExpected, "expected a number after `-`");
        } else if (k == Kind::Int || k == Kind::Float || k == Kind::DurationLit || k == Kind::AngleLit || k == Kind::String ||
                   at("true") || at("false")) {
            bump();
        } else if (k == Kind::Ident) {
            bump();
            while (at("::")) {
                bump();
                if (!name()) break;
            }
            if (at("(")) {
                const Span opener = here();
                bump();
                ++group_depth;
                while (!at_end() && !at(")")) {
                    const std::uint32_t before = peek().index;
                    pattern();
                    if (!at(",")) break;
                    bump();
                    if (peek().index == before) break;
                }
                --group_depth;
                close(")", opener);
            }
        } else {
            unexpected(kExpected, "expected a pattern", "", "", "patterns are a literal, a name, `_` or a variant");
        }
        finish(Kind::Pattern, mark);
    }

    // `every` belongs to `until` and `some`.
    void every() {
        if (!at_word("every") || !same_line()) return;
        const std::size_t mark = start();
        bump();
        expression();
        finish(Kind::EveryClause, mark);
    }
    bool ends_wait() const {
        return at_end() || !same_line() || at("}") || at(",") || at(")") || at("{") || at(";");
    }

    void wait() {
        Depth depth(*this);
        if (!depth.ok) return;
        const std::size_t mark = start();
        bump();
        if (at_end() || !same_line()) {
            unexpected(kExpected, "expected what to wait for on the same line");
        } else if (at_word("until") || at_word("some")) {
            bump();
            expression();
            every();
        } else if (at_word("on")) {
            bump();
            expression();
        } else if ((at_word("tick") || at_word("forever")) && (bump_if_alone())) {
        } else {
            expression();
        }
        finish(Kind::WaitExpr, mark);
    }
    bool bump_if_alone() {
        const Look after = peek_second();
        const bool alone = after.index >= end || (after.newline_before && group_depth == 0) || is(after.index, "}") ||
                           is(after.index, ",") || is(after.index, ")") || is(after.index, "{") || is(after.index, ";");
        if (alone) bump();
        return alone;
    }

    // ---- whole inputs ----

    void run(Fragment fragment) {
        switch (fragment) {
            case Fragment::Items: items(); break;
            case Fragment::Statements:
                while (!at_end()) {
                    statements();
                    if (!at_end()) {
                        unexpected(kUnexpected, "unexpected `", current(), "`");
                        bump();
                    }
                }
                break;
            case Fragment::MatchArms:
            case Fragment::RaceArms:
                while (!at_end()) {
                    arms(fragment == Fragment::RaceArms ? Kind::RaceArm : Kind::MatchArm);
                    if (!at_end()) {
                        unexpected(kUnexpected, "unexpected `", current(), "`");
                        bump();
                    }
                }
                break;
            case Fragment::Expression:
                if (!at_end()) value();
                if (!at_end()) unexpected(kUnexpected, "unexpected `", current(), "`");
                break;
            case Fragment::Pattern:
                pattern();
                if (!at_end()) unexpected(kUnexpected, "unexpected `", current(), "`");
                break;
            case Fragment::Type:
                if (type() && !at_end()) unexpected(kUnexpected, "unexpected `", current(), "`");
                break;
            case Fragment::Annotation:
                if (at("@")) annotation();
                if (!at_end()) unexpected(kUnexpected, "unexpected `", current(), "`");
                break;
        }
    }
    // Everything not yet consumed, so the tree stays whole.
    void take_rest() {
        for (; pos < end; ++pos) push(pos);
    }
};

}  // namespace

namespace {

Expected<Tree> parse_file(std::string_view source, Allocator allocator, bool header) {
    if (source.size() > kMaxSourceBytes) return Error{ErrorCode::InputTooLarge, "source larger than 16 MiB"};
    Tree tree(allocator);
    if (!source.empty() && !tree.text.append(source.data(), source.size())) return kOutOfMemory;
    tree.source_length = static_cast<std::uint32_t>(source.size());
    if (!lex(tree, 0, tree.source_length)) return kOutOfMemory;
    Parser parser(tree, 0);
    parser.header = header;
    parser.items();
    if (parser.oom) return kOutOfMemory;
    parser.aborted ? parser.take_rest() : parser.flush_trivia();
    parser.aborted = false;
    tree.root = parser.finish(Kind::SourceFile, 0);
    if (parser.oom) return kOutOfMemory;
    return tree;
}

}  // namespace

Expected<Tree> parse(std::string_view source, Allocator allocator) { return parse_file(source, allocator, false); }

Expected<Tree> parse_header(std::string_view source, Allocator allocator) { return parse_file(source, allocator, true); }

Expected<std::uint32_t> parse_fragment(Tree& tree, std::string_view text, Fragment fragment) {
    if (text.size() > kMaxSourceBytes || tree.text.size() + text.size() > 4u * std::size_t{kMaxSourceBytes})
        return Error{ErrorCode::InputTooLarge, "edit text too large"};
    const auto begin = static_cast<std::uint32_t>(tree.text.size());
    if (!text.empty() && !tree.text.append(text.data(), text.size())) return kOutOfMemory;
    const auto first_token = static_cast<std::uint32_t>(tree.tokens.size());
    if (!lex(tree, begin, static_cast<std::uint32_t>(tree.text.size()))) return kOutOfMemory;
    Parser parser(tree, first_token);
    parser.run(fragment);
    if (parser.oom) return kOutOfMemory;
    parser.aborted ? parser.take_rest() : parser.flush_trivia();
    parser.aborted = false;
    const std::uint32_t node = parser.finish(Kind::SourceFile, 0);
    if (parser.oom) return kOutOfMemory;
    return node;
}

namespace {

bool significant(const Tree& tree, std::uint32_t child) {
    if (child & kNodeBit) return true;
    const Token& t = tree.tokens[child];
    return t.kind != Kind::Whitespace && t.kind != Kind::Newline && t.kind != Kind::Comment && tree.token_text(t) != ",";
}

bool same_node(const Tree& a, std::uint32_t x, const Tree& b, std::uint32_t y) {
    if (a.nodes[x].kind != b.nodes[y].kind) return false;
    const auto left = a.children_of(x), right = b.children_of(y);
    std::size_t i = 0, j = 0;
    for (;;) {
        while (i < left.size() && !significant(a, left[i])) ++i;
        while (j < right.size() && !significant(b, right[j])) ++j;
        if (i == left.size() || j == right.size()) return i == left.size() && j == right.size();
        if ((left[i] & kNodeBit) != (right[j] & kNodeBit)) return false;
        if (left[i] & kNodeBit) {
            if (!same_node(a, left[i] & ~kNodeBit, b, right[j] & ~kNodeBit)) return false;
        } else if (a.token_text(a.tokens[left[i]]) != b.token_text(b.tokens[right[j]])) {
            return false;
        }
        ++i, ++j;
    }
}

}  // namespace

bool same_shape(const Tree& a, const Tree& b) { return same_node(a, a.root, b, b.root); }

}  // namespace stone
