#include "generator.hpp"
#include "harness.hpp"
#include "support.hpp"

namespace {

constexpr std::uint64_t kGeneratedScripts = 1000;

// Significant tokens, without the separating commas the formatter may drop.
std::string code_of(const stone::Tree& tree) {
    std::string out;
    for (const stone::Token& token : tree.tokens) {
        if (token.kind == stone::Kind::Whitespace || token.kind == stone::Kind::Newline || token.kind == stone::Kind::Comment)
            continue;
        if (tree.token_text(token) != ",") out += std::string(tree.token_text(token)) + " ";
    }
    return out;
}

// Where each comment sits: the token before it, and whether it trails that token's line.
std::string comment_places(const stone::Tree& tree) {
    std::string out, previous;
    bool newline = false;
    for (const stone::Token& token : tree.tokens) {
        if (token.kind == stone::Kind::Newline) newline = true;
        else if (token.kind == stone::Kind::Comment) out += previous + (newline ? " own|" : " trailing|");
        else if (token.kind != stone::Kind::Whitespace && token.kind != stone::Kind::EndOfFile && tree.token_text(token) != ",") {
            previous = tree.token_text(token);
            newline = false;
        }
    }
    return out;
}

// Formats twice and checks that nothing but layout changed.
void expect_stable(const std::string& source) {
    auto before = stone::parse(source);
    REQUIRE(before);
    CHECK_MSG(before->diagnostics.empty(), source);
    if (!before->diagnostics.empty()) return;
    auto once = stone::format(*before);
    REQUIRE(once);
    const std::string first = support::text_of(*once);
    auto after = stone::parse(first);
    REQUIRE(after);
    CHECK_MSG(after->diagnostics.empty(), source + "\n---\n" + first);
    CHECK_MSG(stone::same_shape(*before, *after), source + "\n---\n" + first);
    CHECK_MSG(code_of(*before) == code_of(*after), source + "\n---\n" + first);
    CHECK_MSG(comment_places(*before) == comment_places(*after), source + "\n---\n" + first);
    CHECK_MSG(support::comments_of(*before) == support::comments_of(*after), source + "\n---\n" + first);
    CHECK_MSG(support::formatted(first) == first, source + "\n---\n" + first);
}

void expect_format(const char* source, const char* expected) {
    CHECK_MSG(support::formatted(source) == expected, support::formatted(source));
}

}  // namespace

STONE_TEST(format, examples_are_canonical) {
    for (const char* name : support::kExamples) {
        const std::string source = support::golden(name);
        CHECK_MSG(support::formatted(source) == source, support::formatted(source));
    }
}

STONE_TEST(format, repairs_horizontal_layout) {
    for (const char* name : support::kExamples) {
        const std::string source = support::golden(name);
        std::string messy;
        bool line_start = true;
        bool quoted = false;
        for (char c : source) {
            if (line_start && c == ' ') continue;
            line_start = c == '\n';
            if (c == '"') quoted = !quoted;
            if (c == ' ' && !quoted) messy += " \t ";
            else if (c == '\n') messy += " \r\n";
            else messy += c;
        }
        CHECK_MSG(support::formatted(messy) == source, support::formatted(messy));
    }
}

STONE_TEST(format, normalizes) {
    expect_format("use core,ai", "use core, ai\n");
    expect_format("\n\nuse core\n\n\n\nuse ai\n\n\n", "use core\n\nuse ai\n");
    expect_format("fn f(a:i32,b:i32,)->i32{a+b*-1}", "fn f(a: i32, b: i32) -> i32 {\n    a + b * -1\n}\n");
    expect_format("enum M{A,B(u32),}", "enum M { A, B(u32) }\n");
    expect_format("enum M {\n  A,\n  B,\n}", "enum M {\n    A\n    B\n}\n");
    expect_format("fn f() {\n\n    if a {\n    }\n    else {\n        b\n    }\n\n}",
                  "fn f() {\n    if a {} else {\n        b\n    }\n}\n");
    expect_format("fn f() { x = race { a => 1, b => 2 } }", "fn f() {\n    x = race {\n        a => 1\n        b => 2\n    }\n}\n");
    expect_format("fn f() {\n    if a {\n    } // c\n    else {\n        b\n    }\n}\n",
                  "fn f() {\n    if a {} // c\n    else {\n        b\n    }\n}\n");
    expect_format("let X: List<Option<u32>> = [ 1 , 2 ]", "let X: List<Option<u32>> = [1, 2]\n");
}

STONE_TEST(format, structure_comparison_can_say_no) {
    const auto same = [](const char* a, const char* b) {
        auto left = stone::parse(a);
        auto right = stone::parse(b);
        return left && right && stone::same_shape(*left, *right);
    };
    CHECK(same("fn f() {\n    g(a, b,) // x\n}\n", "fn f() { g(a,\n b) }"));
    CHECK(!same("let X: i32 = 1", "let X: i32 = 2"));
    CHECK(!same("fn f() {\n    let mut x = 1\n}", "fn f() {\n    let x = 1\n}"));
    CHECK(!same("pub fn f() {}", "fn f() {}"));
    CHECK(!same("fn f() {\n    a + b * c\n}", "fn f() {\n    (a + b) * c\n}"));
    CHECK(!same("fn f() {\n    a\n    -b\n}", "fn f() {\n    a - b\n}"));
}

STONE_TEST(format, refuses_syntax_errors) {
    auto tree = stone::parse("let X: i32 = 1;");
    REQUIRE(tree);
    auto out = stone::format(*tree);
    CHECK(!out);
    if (!out) CHECK(out.error().code == stone::ErrorCode::Syntax);
}

STONE_TEST(format, generated_scripts) {
    const int before = harness::failures();
    for (std::uint64_t seed = 0; seed < kGeneratedScripts && harness::failures() == before; ++seed)
        expect_stable(support::generate_script(seed));
}

STONE_TEST(format, comments_on_the_examples) {
    for (const char* name : support::kExamples) {
        const std::string source = support::golden(name);
        std::string trailing, leading;
        int n = 0;
        leading = "// first\n";
        for (char c : source) {
            if (c == '\n') trailing += " // t" + std::to_string(++n);
            trailing += c;
            leading += c;
            if (c == '\n') leading += "// l" + std::to_string(++n) + "\n";
        }
        expect_stable(trailing);
        expect_stable(leading);
    }
}
