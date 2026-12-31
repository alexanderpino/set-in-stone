#include <cstring>

#include "harness.hpp"
#include "support.hpp"

namespace {

struct Habit {
    const char* source;
    const char* code;
    const char* confidence;  // null: no fix
    const char* fixed;       // the source after applying the fix
};

const Habit kHabits[] = {
    {"const X: f32 = 1.0\n", "S0101", "certain", "let X: f32 = 1.0\n"},
    {"fn f() {\n    const x = 1\n}\n", "S0101", "certain", "fn f() {\n    let x = 1\n}\n"},
    {"let X: f32 = 1.0;\n", "S0102", "certain", "let X: f32 = 1.0\n"},
    {"fn f() {\n    a(); b()\n}\n", "S0102", "certain", "fn f() {\n    a()\n b()\n}\n"},
    {"fn f() {\n    let y = 2 as f32\n}\n", "S0103", "certain", "fn f() {\n    let y = f32(2)\n}\n"},
    {"fn f() {\n    let y = a.b as u32\n}\n", "S0103", "likely", "fn f() {\n    let y = u32(a.b)\n}\n"},
    {"fn f() {\n    g(&mut q)\n}\n", "S0104", "certain", "fn f() {\n    g(mut q)\n}\n"},
    {"fn f(q: &mut Quest) {\n}\n", "S0104", "certain", "fn f(mut q: Quest) {\n}\n"},
    {"fn f() {\n    g(&q)\n}\n", "S0106", "likely", "fn f() {\n    g(q)\n}\n"},
    {"fn f() {\n    let y = g()?\n}\n", "S0105", nullptr, nullptr},
};

std::string diagnostics_of(const std::string& source) {
    auto tree = stone::parse(source);
    if (!tree) return {};
    auto json = stone::diagnostics_json(*tree, "a.stone");
    return json ? support::text_of(*json) : std::string();
}

std::size_t error_count(const std::string& source) {
    auto tree = stone::parse(source);
    return tree ? tree->diagnostics.size() : 999;
}

}  // namespace

STONE_TEST(diagnostics, rust_habits_have_fixes) {
    for (const Habit& habit : kHabits) {
        const std::string json = diagnostics_of(habit.source);
        auto document = stone::json::parse(json);
        REQUIRE(document);
        const auto root = document->root();
        CHECK(root.get("file").str() == "a.stone");
        CHECK(!root.get("ok").boolean());
        CHECK_MSG(root.get("errors").size() == 1, json);
        const auto error = root.get("errors").at(0);
        CHECK_MSG(error.get("code").str() == habit.code, json);
        CHECK(!error.get("message").str().empty());
        CHECK(error.get("declared_at").type() == stone::json::Type::Null);
        const auto span = error.get("span");
        CHECK(span.get("end").number() >= span.get("start").number());
        CHECK(span.get("line").number() >= 1);
        CHECK(span.get("col").number() >= 1);
        const auto fix = error.get("fix");
        if (habit.confidence == nullptr) {
            CHECK(fix.type() == stone::json::Type::Null);
            CHECK(!error.get("hint").str().empty());
            continue;
        }
        CHECK_MSG(fix.get("confidence").str() == habit.confidence, json);
        std::string fixed = habit.source;
        const auto start = static_cast<std::size_t>(span.get("start").number());
        const auto end = static_cast<std::size_t>(span.get("end").number());
        REQUIRE(start <= end && end <= fixed.size());
        fixed.replace(start, end - start, fix.get("replace_with").str());
        CHECK_MSG(fixed == habit.fixed, fixed);
        CHECK_MSG(error_count(fixed) == 0, fixed);
    }
}

STONE_TEST(diagnostics, no_certain_fix_where_it_would_not_hold) {
    for (const char* source : {"fn f() {\n    let xs = [0; 4]\n}\n", "const fn f() {}\n", "fn f() {\n    let r = &mut q\n}\n",
                               "fn f(&self) {}\n"}) {
        const std::string json = diagnostics_of(source);
        CHECK_MSG(error_count(source) == 1, json);
        CHECK_MSG(json.find("\"certain\"") == std::string::npos, json);
    }
}

STONE_TEST(diagnostics, output_is_compact_and_plain) {
    const std::string json = diagnostics_of("const X: i32 = 1;\n");
    CHECK(!json.empty());
    CHECK(json.find('\n') == std::string::npos);
    CHECK(json.find('\x1b') == std::string::npos);
    CHECK(json.find(": ") == std::string::npos || json.find("\": ") == std::string::npos);
    CHECK(diagnostics_of("use core\n") == "{\"file\":\"a.stone\",\"ok\":true,\"errors\":[]}");
}

STONE_TEST(diagnostics, one_primary_error_per_block) {
    CHECK(error_count("fn f() {\n    a b\n    c d\n}\n") == 1);
    CHECK(error_count("fn f() {\n    a b\n}\nfn g() {\n    c d\n}\n") == 2);
    CHECK(error_count("fn f() {\n    if x {\n        a b\n    }\n    c d\n}\n") == 2);
    CHECK(error_count("const A: i32 = 1\nconst B: i32 = 2\n") == 2);
    CHECK(error_count("fn f() {\n    loop {\n        loop {\n") == 1);
}

STONE_TEST(diagnostics, unclosed_block_names_where_it_opened) {
    const std::string source = "fn f() {\n    a\n";
    auto document = stone::json::parse(diagnostics_of(source));
    REQUIRE(document);
    const auto error = document->root().get("errors").at(0);
    CHECK(error.get("code").str() == "S0003");
    CHECK(static_cast<std::size_t>(error.get("declared_at").get("start").number()) == source.find('{'));
    CHECK(error.get("declared_at").get("line").number() == 1);
}

STONE_TEST(diagnostics, recovery_keeps_later_items_clean) {
    CHECK(error_count("fn f( {\n}\nfn g() {\n}\n") == 1);
    CHECK(error_count("enum { A }\nstate S {\n    a: u32\n}\n") == 1);
    CHECK(error_count("fn f() {\n    x = )\n    y = 2\n}\nfn g() {\n}\n") == 1);
}
