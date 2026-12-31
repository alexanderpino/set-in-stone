// What is not Stone. Each source must give exactly one error, with this code: a second one would mean the first
// sent the checker off course. The list follows "Not in the language" of the spec, the lexical rules, and the shapes
// the negative tests of Rust, Luau and Lua cover; no test text of theirs is copied.
#include <cstddef>
#include <string>

#include "harness.hpp"
#include "stone/check.hpp"

namespace {

struct Case {
    const char* name;
    const char* code;
    const char* source;
    std::size_t size = 0;  // only for a source with a NUL in it
};

const Case kRejected[] = {
    // not in language
    {"null", "E0101", "fn f() {\n    let x = null\n}\n"},
    {"nil", "E0101", "fn f() {\n    let x = nil\n}\n"},
    {"try", "S0002", "fn f() {\n    try { } catch e { }\n}\n"},
    {"throw", "S0002", "fn f() {\n    throw 1\n}\n"},
    {"question", "S0105", "fn f() {\n    let x = g()?\n}\n"},
    {"class", "S0002", "class A { x: u32 }\n"},
    {"extends", "S0002", "struct A extends B { x: u32 }\n"},
    {"trait", "S0002", "trait T { fn g() }\n"},
    {"impl", "S0002", "impl A { fn g() {} }\n"},
    {"macro", "S0002", "fn f() {\n    println!(\"a\")\n}\n"},
    {"macro_rules", "S0002", "macro_rules! m { () => {} }\n"},
    {"generic_fn", "S0002", "fn f<T>(x: T) -> T { x }\n"},
    {"generic_struct", "S0002", "struct A<T> { x: T }\n"},
    {"closure", "S0002", "fn f() {\n    let g = |x| x + 1\n}\n"},
    {"closure_empty", "S0002", "fn f() {\n    let g = || 1\n}\n"},
    {"lifetime", "S0002", "fn f<'a>(x: &'a str) {}\n"},
    {"unsafe", "E0101", "fn f() {\n    unsafe { }\n}\n"},
    {"async", "S0002", "async fn f() {}\n"},
    {"await", "E0101", "fn f() {\n    g().await\n}\n"},
    {"as", "S0103", "fn f() {\n    let x = 1 as f32\n}\n"},
    {"semicolon", "S0102", "fn f() {\n    let x = 1;\n}\n"},
    {"semicolon_item", "S0102", "let A: u32 = 1;\n"},
    {"const", "S0101", "const A: u32 = 1\n"},
    {"static", "S0002", "static A: u32 = 1\n"},
    {"var", "S0002", "fn f() {\n    var x = 1\n}\n"},
    {"ternary", "S0105", "fn f() {\n    let x = true ? 1 : 2\n}\n"},
    {"defer", "S0002", "fn f() {\n    defer g()\n}\n"},
    {"finally", "E0101", "fn f() {\n    finally { }\n}\n"},
    {"while_let", "S0002", "fn f() {\n    while let Some(x) = y { }\n}\n"},
    {"named_arg", "S0003", "fn f() {\n    g(x: 1)\n}\n"},
    {"default_arg", "S0003", "fn f(x: u32 = 1) {}\n"},
    {"ref", "S0106", "fn f() {\n    let x = &y\n}\n"},
    {"deref", "S0002", "fn f() {\n    let x = *y\n}\n"},
    {"ref_mut", "S0104", "fn f() {\n    g(&mut y)\n}\n"},
    {"lambda_fn", "S0002", "fn f() {\n    let g = fn(x) { x }\n}\n"},
    {"nested_fn", "S0002", "fn f() {\n    fn g() {}\n}\n"},
    {"nested_struct", "S0002", "fn f() {\n    struct A { x: u32 }\n}\n"},
    {"import", "S0002", "import a\n"},
    {"mod", "S0002", "mod a { }\n"},
    {"return_arrow_missing", "S0002", "fn f() u32 { 1 }\n"},
    {"incr", "S0002", "fn f() {\n    let mut x = 1\n    x++\n}\n"},
    {"decr", "S0002", "fn f() {\n    let mut x = 1\n    x--\n}\n"},
    {"pow", "S0002", "fn f() {\n    let x = 2 ** 3\n}\n"},
    {"shift", "S0002", "fn f() {\n    let x = 1 << 2\n}\n"},
    {"bitand", "S0002", "fn f() {\n    let x = 1 & 2\n}\n"},
    {"bitor", "S0002", "fn f() {\n    let x = 1 | 2\n}\n"},
    {"xor", "S0005", "fn f() {\n    let x = 1 ^ 2\n}\n"},
    {"not_equal_lua", "S0005", "fn f() {\n    let x = 1 ~= 2\n}\n"},
    {"and_word", "S0002", "fn f() {\n    let x = true and false\n}\n"},
    {"or_word", "S0002", "fn f() {\n    let x = true or false\n}\n"},
    {"not_word", "S0002", "fn f() {\n    let x = not true\n}\n"},
    {"strict_eq", "S0002", "fn f() {\n    let x = 1 === 2\n}\n"},
    {"walrus", "S0002", "fn f() {\n    x := 1\n}\n"},
    {"elif", "S0002", "fn f() {\n    if true { } elif false { }\n}\n"},
    {"else_if_no_brace", "S0002", "fn f() {\n    if true { } else g()\n}\n"},
    {"if_no_brace", "S0002", "fn f() {\n    if true g()\n}\n"},
    {"inclusive_range", "S0002", "fn f() {\n    for i in 0..=3 { }\n}\n"},
    {"c_for", "S0002", "fn f() {\n    for (i = 0; i < 3; i += 1) { }\n}\n"},
    {"single_quote", "S0005", "fn f() {\n    let s = 'a'\n}\n"},
    {"turbofish", "S0002", "fn f() {\n    let x = g::<u32>()\n}\n"},
    {"tuple", "S0003", "fn f() {\n    let x = (1, 2)\n}\n"},
    {"unit_value", "S0002", "fn f() {\n    let x = ()\n}\n"},
    {"map_literal", "S0002", "fn f() {\n    let x = { \"a\": 1 }\n}\n"},
    {"array_repeat", "S0003", "fn f() {\n    let x = [0; 4]\n}\n"},
    {"slice", "E0101", "fn f() {\n    let x = y[0..2]\n}\n"},
    {"label", "S0005", "fn f() {\n    'outer: loop { }\n}\n"},
    {"goto", "S0002", "fn f() {\n    goto done\n}\n"},
    // lexer
    {"unterminated_string", "S0004", "fn f() {\n    let s = \"abc\n}\n"},
    {"unterminated_string_eof", "S0004", "let A: str = \"abc"},
    {"unterminated_block_comment", "S0011", "fn f() {}\n/* abc\n"},
    {"bad_escape", "S0004", "fn f() {\n    let s = \"a\\qb\"\n}\n"},
    {"bare_backslash", "S0005", "fn f() {\n    let x = \\\n}\n"},
    {"control_char", "S0005", "fn f() {\n    let x = 1 \001\n}\n"},
    {"nul", "S0005", "fn f() {\n    let x = 1 \000\n}\n", 27},
    {"non_ascii_ident", "S0005", "fn f() {\n    let n\303\251 = 1\n}\n"},
    {"hex", "S0006", "fn f() {\n    let x = 0x1F\n}\n"},
    {"binary", "S0006", "fn f() {\n    let x = 0b12\n}\n"},
    {"digit_separator", "S0006", "fn f() {\n    let x = 1_000\n}\n"},
    {"exponent", "S0006", "fn f() {\n    let x = 1e9\n}\n"},
    {"trailing_dot", "S0002", "fn f() {\n    let x = 1.\n}\n"},
    {"leading_dot", "S0001", "fn f() {\n    let x = .5\n}\n"},
    {"two_dots", "S0002", "fn f() {\n    let x = 1.2.3\n}\n"},
    {"bad_suffix", "S0006", "fn f() {\n    let x = 1abc\n}\n"},
    {"bad_duration", "S0006", "fn f() {\n    let x = 1h\n}\n"},
    {"float_suffix", "S0006", "fn f() {\n    let x = 1.0f32\n}\n"},
    {"dollar", "S0005", "fn f() {\n    let x = $y\n}\n"},
    {"at_in_expr", "S0002", "fn f() {\n    let x = @y\n}\n"},
    {"hash", "S0005", "fn f() {\n    # comment\n}\n"},
    {"lua_comment", "E0101", "fn f() {\n    -- comment\n}\n"},
    {"backtick", "S0005", "fn f() {\n    let s = `a`\n}\n"},
    // structure
    {"unclosed_fn", "S0003", "fn f() {\n"},
    {"unclosed_paren", "S0003", "fn f() {\n    g(1\n}\n"},
    {"unclosed_bracket", "S0003", "fn f() {\n    let x = [1\n}\n"},
    {"stray_close", "S0001", "fn f() {}\n}\n"},
    {"mismatched", "S0003", "fn f() {\n    g(1]\n}\n"},
    {"statement_at_top", "S0002", "g()\n"},
    {"expr_at_top", "S0002", "1 + 1\n"},
    {"two_on_line", "S0002", "fn f() {\n    let a = 1 let b = 2\n}\n"},
    {"two_calls_on_line", "S0002", "fn f() {\n    g() h()\n}\n"},
    {"leading_operator", "S0002", "fn f() {\n    let x = 1\n        + 2\n}\n"},
    {"missing_value", "S0002", "fn f() {\n    let x =\n}\n"},
    {"missing_name", "S0002", "fn f() {\n    let = 1\n}\n"},
    {"missing_operand", "S0002", "fn f() {\n    let x = 1 +\n}\n"},
    {"double_operator", "S0002", "fn f() {\n    let x = 1 + * 2\n}\n"},
    {"chained_compare", "S0010", "fn f() {\n    let x = 1 < 2 < 3\n}\n"},
    {"assign_in_condition", "S0002", "fn f() {\n    if x = 1 { }\n}\n"},
    {"assign_chain", "S0002", "fn f() {\n    a = b = c\n}\n"},
    {"assign_to_literal", "S0002", "fn f() {\n    1 = 2\n}\n"},
    {"assign_to_call", "S0002", "fn f() {\n    g() = 2\n}\n"},
    {"assign_to_sum", "S0002", "fn f() {\n    a + b = 2\n}\n"},
    {"let_without_value", "S0002", "fn f() {\n    let x: u32\n}\n"},
    {"keyword_as_name", "S0002", "fn f() {\n    let struct = 1\n}\n"},
    {"keyword_as_param", "S0002", "fn f(match: u32) {}\n"},
    {"keyword_as_fn", "S0002", "fn loop() {}\n"},
    {"param_without_type", "S0002", "fn f(x) {}\n"},
    {"trailing_comma_twice", "S0002", "fn f(a: u32,, b: u32) {}\n"},
    {"leading_comma", "S0002", "fn f() {\n    g(, 1)\n}\n"},
    {"missing_comma_args", "S0003", "fn f() {\n    g(1 2)\n}\n"},
    {"empty_generic", "S0002", "fn f(x: Option<>) {}\n"},
    {"unclosed_generic", "S0003", "fn f(x: Option<u32) {}\n"},
    {"field_without_type", "S0002", "struct A { x }\n"},
    {"variant_without_comma", "S0002", "enum E { A B }\n"},
    {"arm_without_arrow", "S0002", "fn f() {\n    match x {\n        1 2\n    }\n}\n"},
    {"arm_thin_arrow", "S0002", "fn f() {\n    match x {\n        1 -> 2\n    }\n}\n"},
    {"arms_without_comma", "S0002", "fn f() {\n    match x { 1 => 2 3 => 4 }\n}\n"},
    {"struct_literal_in_condition", "S0002", "fn f() {\n    if a == P { x: 1 } { }\n}\n"},
    {"return_outside", "S0002", "return 1\n"},
    {"break_outside_loop", "E0604", "fn f() {\n    break\n}\n"},
    {"continue_outside_loop", "E0604", "fn f() {\n    continue\n}\n"},
    {"wait_in_fn", "E0601", "fn f() {\n    wait tick\n}\n"},
    {"self_in_fn", "E0401", "fn f() {\n    let x = self\n}\n"},
    {"annotation_nowhere", "S0002", "@range(0, 1)\n"},
    {"pub_twice", "S0012", "pub pub fn f() {}\n"},
    {"mut_top_let", "S0002", "let mut A: u32 = 1\n"},
    {"behavior_no_body", "S0002", "behavior b()\n"},
    {"race_without_arrow", "S0002", "behavior b() {\n    race {\n        a wait 1s\n    }\n}\n"},
    {"wait_nothing", "S0002", "behavior b() {\n    wait\n}\n"},
    {"hold_nothing", "S0002", "behavior b() {\n    hold\n}\n"},
    {"else_alone", "S0002", "fn f() {\n    else { }\n}\n"},
    {"arm_outside_match", "S0002", "fn f() {\n    A => 1\n}\n"},
    {"dot_without_name", "S0002", "fn f() {\n    a.\n}\n"},
    {"path_without_name", "S0002", "fn f() {\n    let x = E::\n}\n"},
};

std::string codes_of(std::string_view source) {
    const stone::SourceInput input{"s.stone", source, false};
    auto module = stone::check({&input, 1});
    if (!module) return "<failed>";
    std::string out;
    for (const stone::CheckDiagnostic& d : module->diagnostics) {
        if (!out.empty()) out += ' ';
        out += d.code;
    }
    return out;
}

const char* const kValid =
    "struct P { x: u32 }\n"
    "fn pick(a: u32, xs: List<u32, 4>) -> u32 {\n"
    "    let mut n = a +\n"
    "        1\n"
    "    for i in 0..n {\n"
    "        if i == (P { x: 1 }).x {\n"
    "            n += xs.len()\n"
    "        }\n"
    "    }\n"
    "    let s = \"a \\\" \\\\ \\n \\t\"\n"
    "    n\n"
    "}\n";

}  // namespace

STONE_TEST(reject, each_source_gives_its_one_error) {
    for (const Case& c : kRejected) {
        const std::string found = codes_of(c.size == 0 ? std::string_view(c.source) : std::string_view(c.source, c.size));
        CHECK_MSG(found == c.code, std::string(c.name) + ": expected " + c.code + ", found " + found);
    }
}

// A token that Stone never has is refused wherever it is put, before every token of a valid script.
STONE_TEST(reject, a_foreign_token_is_refused_anywhere) {
    const std::string valid = kValid;
    CHECK_MSG(codes_of(valid).empty(), codes_of(valid));
    auto tree = stone::parse(valid);
    REQUIRE(tree);
    for (const stone::Token& token : tree->tokens) {
        const std::string_view text = tree->token_text(token);
        if (text.empty() || text[0] == ' ' || text[0] == '\n') continue;
        for (const char* foreign : {";", "?", "&", "$", "`", " as ", " const "}) {
            std::string broken = valid;
            broken.insert(token.offset, foreign);
            // inside a string it would only be text
            CHECK_MSG(!codes_of(broken).empty(), broken);
        }
    }
}

// Deep nesting ends in an error, not in a crash.
STONE_TEST(reject, nesting_has_a_limit) {
    for (const auto& [open, close] : {std::pair{"(", ")"}, std::pair{"[", "]"}, std::pair{"{", "}"}, std::pair{"-", ""},
                                      std::pair{"g(", ")"}, std::pair{"if true {", "}"}}) {
        std::string source = "fn f() {\n    ";
        for (int i = 0; i < 100'000; ++i) source += open;
        source += "1";
        for (int i = 0; i < 100'000; ++i) source += close;
        const std::string found = codes_of(source + "\n}\n");
        CHECK_MSG(found == "S0007", std::string(open) + ": " + found.substr(0, 60));
    }
}
