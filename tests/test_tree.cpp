#include "generator.hpp"
#include "harness.hpp"
#include "support.hpp"

namespace {

// The source rebuilt from the leaves of the tree, so a token that fell out of the tree is missed.
std::string tokens_joined(const stone::Tree& tree) { return support::leaves_of(tree); }

void expect_lossless(const std::string& source) {
    auto tree = stone::parse(source);
    REQUIRE(tree);
    CHECK_MSG(tokens_joined(*tree) == source, source);
}

std::string first_code(const std::string& source) {
    auto tree = stone::parse(source);
    if (!tree) return "parse failed";
    return tree->diagnostics.empty() ? "" : tree->diagnostics[0].code;
}

}  // namespace

STONE_TEST(tree, golden_files_are_the_part_c_blocks) {
    const std::string spec = support::read_file(std::string(STONE_SOURCE_DIR) + "/stone-spec-v1.0.md");
    std::size_t at = 0;
    for (const char* name : support::kExamples) {
        const std::size_t begin = spec.find("```rust\n", at);
        REQUIRE(begin != std::string::npos);
        const std::size_t end = spec.find("```", begin + 8);
        REQUIRE(end != std::string::npos);
        CHECK(support::golden(name) == spec.substr(begin + 8, end - begin - 8));
        at = end + 3;
    }
}

STONE_TEST(tree, examples_parse_without_diagnostics) {
    for (const char* name : support::kExamples) {
        auto tree = stone::parse(support::golden(name));
        REQUIRE(tree);
        CHECK_MSG(tree->diagnostics.empty(), name);
    }
}

STONE_TEST(tree, is_lossless) {
    for (const char* name : support::kExamples) expect_lossless(support::golden(name));
    for (std::uint64_t seed = 0; seed < 200; ++seed) expect_lossless(support::generate_script(seed));
    expect_lossless("");
    expect_lossless("\xEF\xBB\xBF let x: i32 = 1 $ # ~ \"open\r\n\t/* c */ } ) ] const ; &mut ?");
    expect_lossless(std::string("a\0b", 3));
}

STONE_TEST(tree, accepts_the_grammar) {
    const char* const accepted[] = {
        "use core",
        "let UP: Vec3 = Vec3 { x: 0.0, y: 1.0, z: 0.0 }",
        "struct P { a: f32 = 1.0, b: List<Vec3, 4> }",
        "enum M { A, B(EntityId), C(Vec3, u32) }",
        "enum M {\n    A\n    B\n}",
        "state S {\n    home: Vec3\n    r: Result<u32, PayError> = Ok(0)\n    invariant n < 3\n}",
        "pub fn f(x: f32, mut y: List<u32>) -> f32 {\n    x\n}",
        "fn f(x: f32) -> f32\n    requires x > 0.0\n    ensures x > 0.0\n{\n    x\n}",
        "system regen(mut h: Health, r: Regen) {\n    h.hp = min(h.hp + r.rate * dt(), h.max)\n}",
        "behavior b() {\n    let v = self.Velocity.linear.xz\n}",
        "behavior b() {\n    a += 1\n    a -= 1\n    xs[0] *= 2\n    self.a.b /= 2\n}",
        "behavior b() {\n    if let Some(t) = e.Transform {\n        f(t)\n    } else {\n        return\n    }\n}",
        "behavior b() {\n    let r: Result<u32, E> = f()\n    match r {\n        Ok(v) => v\n        Err(E::A(_)) => 0\n    }\n}",
        "behavior b() {\n    let x = a +\n        b\n    f(a\n        , b)\n}",
        "behavior b() {\n    if x == (P { a: 1 }) {\n    }\n}",
        "behavior b() {\n    x = Some(wait some self.P.t every 100ms)\n    if wait f() {\n    }\n}",
        "behavior b() {\n    for i in 0..n {\n        continue\n    }\n    while i < 3 {\n        break\n    }\n}",
        "behavior b() {\n    race { a => wait 1s, c => wait tick }\n}",
        "behavior b() {\n    wait forever\n    let es = wait on E(a, _)\n    wait until a every 1s\n}",
        "behavior b() {\n    if wait some opt {\n    }\n    match x {\n        _ => 1\n    }\n}",
        "behavior b() {\n    if let Ok(v) = wait pay(a, 2) {\n    }\n}",
        "behavior b() {\n    let a = -1 - -x\n    let c = !d && e || f\n    let g = 90deg + 10min\n}",
    };
    for (const char* source : accepted) {
        auto tree = stone::parse(source);
        REQUIRE(tree);
        CHECK_MSG(tree->diagnostics.empty(), source);
    }
}

STONE_TEST(tree, rejects_what_is_not_stone) {
    const char* const rejected[] = {
        "behavior b() {\n    a\n    .b()\n}",       // a newline ends the statement
        "behavior b() {\n    a b\n}",                // two statements on one line
        "behavior b() {\n    a < b < c\n}",          // comparisons do not chain
        "behavior b() {\n    x = 1 + wait 1s\n}",    // wait in an operand
        "behavior b() {\n    f(wait 1s, 2)\n}",      // wait is not the sole argument
        "behavior b() {\n    1 = 2\n}",              // not a place
        "pub let X: i32 = 1",                        // only `fn` is shared with `pub`
        "behavior b() {\n",                          // unclosed
        "fn f() {\n    \"abc\n}",                    // unterminated string
        "let x: i32 = 12kg",                         // unknown suffix
        "let x: i32 = 1 /* no */",                   // block comment
        "}",
    };
    for (const char* source : rejected) CHECK_MSG(!first_code(source).empty(), source);
}

STONE_TEST(tree, limits_nesting) {
    for (const char* opener : {"(", "[", "!", "-", "a[", "f(", "{ ", "if a { ", "loop { "}) {
        std::string source = "fn f() {\n    x = ";
        for (int i = 0; i < 100'000; ++i) source += opener;
        CHECK_MSG(first_code(source) == "S0007", opener);
    }
    for (const char* link : {".b", "()", "[0]"}) {
        std::string source = "fn f() {\n    x = a";
        for (int i = 0; i < 100'000; ++i) source += link;
        CHECK_MSG(first_code(source) == "S0007", link);
    }
    for (const char* opener : {"let x: Option<", "match x {\n Some("}) {
        std::string source = "fn f() {\n    ";
        source += opener;
        for (int i = 0; i < 100'000; ++i) source += std::string_view(opener).find('<') != std::string_view::npos ? "Option<" : "Some(";
        CHECK_MSG(first_code(source) == "S0007", opener);
    }
    std::string chain = "fn f() {\n    x = 1";
    for (int i = 0; i < 100'000; ++i) chain += " + 1";
    chain += "\n}";
    CHECK(first_code(chain).empty());
    bool ok = false;
    support::formatted(chain, &ok);
    CHECK(ok);
}
