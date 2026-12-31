// The checker against the scripts in tests/rules and tests/review-cases and the Part C examples.
#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <system_error>
#include <unordered_map>

#include "harness.hpp"
#include "stone/check.hpp"
#include "support.hpp"

namespace {

namespace fs = std::filesystem;

const std::string kTests = std::string(STONE_SOURCE_DIR) + "/tests/";

struct Source {
    std::string name, text;
    bool header;
};

Source load(const fs::path& path) {
    return {path.filename().string(), support::read_file(path.string()), path.extension() == ".stonehost"};
}

struct Report {
    std::string code;
    std::uint32_t file, start;
    std::uint32_t fix_start, fix_end;
    std::string replacement;
    bool certain;
    std::string message;
};

std::vector<Report> run(const std::vector<Source>& sources) {
    std::vector<stone::SourceInput> inputs;
    for (const Source& s : sources) inputs.push_back({s.name, s.text, s.header});
    auto module = stone::check(inputs);
    std::vector<Report> out;
    if (!module) {
        out.push_back({"<failed>", 0, 0, 0, 0, "", false, module.error().message});
        return out;
    }
    const std::string_view strings = stone::view(module->strings);
    for (const stone::CheckDiagnostic& d : module->diagnostics) {
        const bool certain = d.confidence != nullptr && std::string_view(d.confidence) == "certain";
        out.push_back({d.code, d.file, d.start, d.fix_start, d.fix_end,
                       d.confidence ? std::string(strings.substr(d.replace_start, d.replace_length)) : std::string(), certain,
                       std::string(strings.substr(d.message_start, d.message_length))});
    }
    return out;
}

std::string listing(const std::vector<Report>& reports) {
    std::string out;
    for (const Report& r : reports) out += r.code + "@" + std::to_string(r.start) + " " + r.message + "; ";
    return out;
}

std::vector<fs::path> files_in(const char* directory) {
    std::vector<fs::path> out;
    std::error_code error;
    for (fs::directory_iterator it(kTests + directory, error), end; !error && it != end; it.increment(error))
        out.push_back(it->path());
    std::sort(out.begin(), out.end());
    return out;
}

// The shared header, the file's `.lib.stone` when it has one, and the file itself last.
std::vector<Source> with_context(const fs::path& path) {
    std::vector<Source> sources;
    if (path.extension() == ".stone") {
        sources.push_back(load(kTests + "rules/t.stonehost"));
        const std::string name = path.filename().string();
        const fs::path lib = path.parent_path() / (name.substr(0, name.find('.')) + ".lib.stone");
        std::error_code error;
        if (fs::exists(lib, error)) sources.push_back(load(lib));
    }
    sources.push_back(load(path));
    return sources;
}

bool is_case(const fs::path& path, const char* marker) {
    return path.filename().string().find(marker) != std::string::npos;
}

std::string code_of(const fs::path& path) {
    const std::string name = path.filename().string();
    return name.substr(0, name.find('.'));
}

std::vector<Source> part_c() {
    std::vector<Source> sources{load(kTests + "golden/host.stonehost")};
    for (const char* name : support::kExamples) sources.push_back(load(kTests + "golden/" + name + ".stone"));
    return sources;
}

}  // namespace

STONE_TEST(checker, part_c_examples_are_accepted) {
    const auto reports = run(part_c());
    CHECK_MSG(reports.empty(), listing(reports));
}

STONE_TEST(checker, each_rejected_script_gives_its_code_once) {
    int seen = 0;
    for (const fs::path& path : files_in("rules")) {
        if (!is_case(path, ".bad.")) continue;
        ++seen;
        const auto reports = run(with_context(path));
        CHECK_MSG(reports.size() == 1 && reports[0].code == code_of(path), path.filename().string() + ": " + listing(reports));
    }
    CHECK(seen >= 50);
}

STONE_TEST(checker, accepted_scripts_pass) {
    int seen = 0;
    for (const fs::path& path : files_in("rules")) {
        if (!is_case(path, ".ok.")) continue;
        ++seen;
        const auto reports = run(with_context(path));
        CHECK_MSG(reports.empty(), path.filename().string() + ": " + listing(reports));
    }
    CHECK(seen >= 50);
}

STONE_TEST(checker, review_cases_are_rejected) {
    const auto cases = files_in("review-cases");
    CHECK(cases.size() == 5);
    for (const fs::path& path : cases) {
        const std::string text = support::read_file(path.string());
        const std::size_t from = text.find(": ") + 2;
        const std::string expected = text.substr(from, text.find('\n', from) - from);
        const auto reports = run(with_context(path));
        std::string codes;
        for (const Report& r : reports) codes += (codes.empty() ? "" : " ") + r.code;
        CHECK_MSG(codes == expected, path.filename().string() + ": " + listing(reports));
    }
}

// What reviews found; each file says which codes it must give, or `ok`.
STONE_TEST(checker, regressions) {
    int seen = 0;
    for (const fs::path& path : files_in("regressions")) {
        ++seen;
        const std::string text = support::read_file(path.string());
        const std::size_t from = text.find(": ") + 2;
        const std::string expected = text.substr(from, text.find('\n', from) - from);
        const auto reports = run(with_context(path));
        std::string codes;
        for (const Report& r : reports) codes += (codes.empty() ? "" : " ") + r.code;
        CHECK_MSG(codes == (expected == "ok" ? "" : expected), path.filename().string() + ": " + listing(reports));
    }
    CHECK(seen >= 40);
}

STONE_TEST(checker, certain_fixes_remove_their_error) {
    int applied = 0;
    auto paths = files_in("rules");
    for (const fs::path& path : files_in("regressions")) paths.push_back(path);
    for (const fs::path& path : paths) {
        if (!is_case(path, ".bad.") && path.parent_path().filename() != "regressions") continue;
        auto sources = with_context(path);
        const auto reports = run(sources);
        // each certain fix on its own: no error is left where it wrote, and a single error is gone altogether
        for (const Report& r : reports) {
            if (!r.certain) continue;
            auto fixed = sources;
            fixed[r.file].text.replace(r.fix_start, r.fix_end - r.fix_start, r.replacement);
            const auto again = run(fixed);
            ++applied;
            const std::string what = path.filename().string() + " after `" + r.replacement + "`: " + listing(again);
            if (reports.size() == 1) CHECK_MSG(again.empty(), what);
            for (const Report& left : again)
                CHECK_MSG(left.file != r.file || left.start < r.fix_start || left.start >= r.fix_start + r.replacement.size(), what);
        }
    }
    CHECK(applied >= 5);
}

// Every code the checker can report is documented and has a rejected and an accepted script.
STONE_TEST(checker, every_code_is_documented_and_tested) {
    const std::string documented = support::read_file(std::string(STONE_SOURCE_DIR) + "/docs/errors.md");
    std::error_code error;
    std::vector<std::string> codes;
    for (fs::directory_iterator it(std::string(STONE_SOURCE_DIR) + "/src/check", error), end; !error && it != end;
         it.increment(error)) {
        const std::string text = support::read_file(it->path().string());
        for (std::size_t at = text.find('"'); at != std::string::npos; at = text.find('"', at + 1)) {
            if (at + 6 >= text.size() || text[at + 6] != '"' || (text[at + 1] != 'E' && text[at + 1] != 'H') || text[at + 2] != '0')
                continue;
            codes.push_back(text.substr(at + 1, 5));
        }
    }
    CHECK(codes.size() > 50);
    for (const std::string& code : codes) {
        CHECK_MSG(documented.find("| " + code + " |") != std::string::npos, code + " is not in docs/errors.md");
        const std::string extension = code[0] == 'H' ? ".stonehost" : ".stone";
        CHECK_MSG(fs::exists(kTests + "rules/" + code + ".bad" + extension, error) &&
                      fs::exists(kTests + "rules/" + code + ".ok" + extension, error),
                  code + " has no script pair");
    }
}

STONE_TEST(checker, one_unknown_name_in_a_long_expression_is_one_error) {
    const auto reports = run({{"s.stone", "fn f() -> f32 {\n    a + b * c - d / e\n}\n", false}});
    CHECK_MSG(reports.size() == 1, listing(reports));
}

STONE_TEST(checker, missing_use_points_at_the_call_and_fixes_the_use_line) {
    auto sources = with_context(kTests + "rules/E0103.bad.stone");
    sources.back().text = "use nothing\nfn f() -> f32 { LIMIT }\n";
    sources.insert(sources.begin(), {"n.stonehost", "host nothing\n", true});
    const auto reports = run(sources);
    REQUIRE(reports.size() == 1 && reports[0].certain);
    CHECK(reports[0].code == "E0103" && reports[0].start > reports[0].fix_start && reports[0].replacement == ", t");
}

STONE_TEST(checker, frame_error_names_the_size_per_arm) {
    const std::string script =
        "behavior b() {\n    race {\n        big => {\n            let xs: List<Vec3, 90> = []\n            wait tick\n"
        "            let n = xs.len()\n        }\n        small => wait tick\n    }\n}\n";
    const auto reports = run({{"s.stone", script, false}});
    REQUIRE(reports.size() == 1 && reports[0].code == "E0802");
    CHECK_MSG(reports[0].message.find("big") != std::string::npos && reports[0].message.find("small") != std::string::npos,
              reports[0].message);
}

STONE_TEST(checker, syntax_errors_are_reported_and_nothing_else_is_checked) {
    const auto reports = run({{"s.stone", "const X: i32 = missing\n", false}});
    REQUIRE(reports.size() == 1);
    CHECK(reports[0].code == "S0101");
}

STONE_TEST(checker, schema_lists_inferred_effects) {
    const auto sources = part_c();
    std::vector<stone::SourceInput> inputs;
    for (const Source& s : sources) inputs.push_back({s.name, s.text, s.header});
    auto module = stone::check(inputs);
    REQUIRE(module);
    auto json = stone::schema_json(*module);
    REQUIRE(json);
    const std::string text = support::text_of(*json);
    auto document = stone::json::parse(text);
    REQUIRE(document);
    bool found = false;
    for (auto item = document->root().get("scripts").first(); item; item = item.next()) {
        CHECK_MSG(item.get("file").str() != "host.stonehost", std::string(item.get("name").str()));
        if (item.get("name").str() == "player_dash") {
            std::string reads;
            for (auto e = item.get("reads").first(); e; e = e.next()) reads += std::string(e.str()) + " ";
            CHECK_MSG(reads == "self.Facing ", reads);  // what is written is not listed as read too
        }
        if (item.get("name").str() != "fight") continue;
        found = true;
        std::string emits;
        for (auto e = item.get("emits").first(); e; e = e.next()) emits += std::string(e.str()) + " ";
        CHECK_MSG(emits == "damage ", emits);
        CHECK(item.get("frame_bytes").number() > 0);
    }
    CHECK(found);
}

// Analyses that revisit a part must not do so once per nesting level or per path.
STONE_TEST(checker, nested_loops_and_structs_end_quickly) {
    std::string loops = "behavior b() {\n    let mut x: u32 = 0\n";
    for (int i = 0; i < 60; ++i) loops += "while x < 9 {\n    let y" + std::to_string(i) + " = x\n    wait tick\n";
    for (int i = 59; i >= 0; --i) loops += "x = x + y" + std::to_string(i) + "\n}\n";
    loops += "}\n";
    CHECK(run({{"s.stone", loops, false}}).empty());
    std::string structs;
    for (int i = 0; i < 30; ++i)
        structs += "struct S" + std::to_string(i) + " { a: S" + std::to_string(i + 1) + ", b: S" + std::to_string(i + 1) + " }\n";
    structs += "struct S30 { n: u32 }\nstate Keep { s: S0 }\n";
    CHECK(run({{"s.stone", structs, false}}).empty());
}

// Requirement: a 500-line script is checked in under 50 ms at p99 in a release build.
STONE_TEST(checker, five_hundred_lines_are_checked_in_time) {
    std::string script = "use core, ai\n";
    int lines = 1;
    for (int i = 0; lines < 500; ++i) {
        const std::string n = std::to_string(i);
        script += "state S" + n + " {\n    target: EntityId\n    count: u32 = 0\n}\n"
                  "behavior b" + n + "(mut st: S" + n + ")\n    writes(self.Velocity)\n{\n"
                  "    loop {\n        if let Some(t) = st.target.Transform {\n            let d = distance(self.Transform.pos, t.pos)\n"
                  "            if d > 2.0 {\n                wait move_to(t.pos, 3.0)\n            } else {\n"
                  "                damage(st.target, d * 2.0)\n            }\n        }\n"
                  "        st.count = min(st.count + 1, 100)\n        wait 100ms\n    }\n}\n";
        lines += 20;
    }
    std::vector<Source> sources{load(kTests + "golden/host.stonehost"), {"big.stone", script, false}};
    CHECK_MSG(run(sources).empty(), listing(run(sources)));
    std::vector<double> times;
    for (int i = 0; i < 100; ++i) {
        const auto start = std::chrono::steady_clock::now();
        const auto reports = run(sources);
        times.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
    std::sort(times.begin(), times.end());
    std::printf("  checked %d lines: median %.2f ms, p99 %.2f ms\n", lines, times[50], times[98]);
    // the limit is for release builds; sanitizers make the same work many times slower
    if (!STONE_SANITIZED) CHECK(times[98] < 50.0);
}

// Input built to make a naive implementation recurse without end or take quadratic or exponential time.
STONE_TEST(checker, hostile_input_ends_quickly) {
    const auto quick = [](const char* what, const std::string& script) {
        const auto start = std::chrono::steady_clock::now();
        (void)run({{"s.stone", script, false}});
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::printf("  %s: %.2f s\n", what, seconds);
        CHECK_MSG(seconds < (STONE_SANITIZED ? 20.0 : 2.0), what);
    };
    quick("self-referring variable", "fn f() {\n    let mut r = None\n    r = Some(Err(r))\n    let n: u32 = r\n}\n");
    quick("two such variables",
          "fn f() {\n    let mut r = None\n    let mut q = None\n    r = Some(Err(r))\n    q = Some(Err(q))\n    r = q\n}\n");
    std::string doubled = "fn f() {\n    let x0: u32 = 0\n";
    for (int i = 1; i <= 40; ++i) {
        const std::string n = std::to_string(i), p = std::to_string(i - 1);
        doubled += "    let mut x" + n + " = Ok(x" + p + ")\n    x" + n + " = Err(x" + p + ")\n";
    }
    doubled += "    let z: u32 = x40\n}\n";
    quick("doubling type", doubled);
    std::string functions, variants = "enum V {\n", arms;
    for (int i = 0; i < 30'000; ++i) {
        const std::string n = std::to_string(i);
        functions += "fn f" + n + "() {}\n";
        variants += "    A" + n + "\n";
        arms += "        V::A" + n + " => 1\n";
    }
    quick("many functions", functions);
    quick("many variants", variants + "}\nfn f(v: V) -> u32 {\n    match v {\n" + arms + "    }\n}\n");
    std::string locals = "fn f() {\n";
    for (int i = 0; i < 30'000; ++i) locals += "    let a" + std::to_string(i) + " = 1\n";
    quick("many locals", locals + "}\n");
    std::string unknown;
    for (int i = 0; i < 30'000; ++i) unknown += "fn g" + std::to_string(i) + "() {\n    nothing()\n}\n";
    quick("many errors", unknown);
    std::string chain = "struct S0 { n: u32 }\n";
    for (int i = 1; i <= 20'000; ++i)
        chain += "struct S" + std::to_string(i) + " { a: S" + std::to_string(i - 1) + " }\n";
    chain += "state Keep { s: S20000 }\n";
    quick("long chain of structs", chain);
    CHECK(run({{"s.stone", chain, false}}).empty());

    // A variant with very many payloads, matched on the last one.
    std::string payloads = "enum W {\n    P(bool", skipped;
    for (int i = 1; i < 4000; ++i) payloads += ", bool", skipped += "_, ";
    payloads += ")\n    Q\n}\nfn f(v: W) -> u32 {\n    match v {\n        W::P(" + skipped + "true) => 1\n        W::P(" + skipped +
                "false) => 2\n        W::Q => 3\n    }\n}\n";
    quick("wide variant", payloads);
    CHECK(run({{"s.stone", payloads, false}}).empty());

    // Complete, but more columns matter than the check follows: it says so instead of naming a case.
    std::string deep = "enum D {\n    P(bool";
    for (int i = 1; i < 130; ++i) deep += ", bool";
    deep += ")\n}\nfn f(v: D) -> u32 {\n    match v {\n";
    for (int row = 0; row <= 130; ++row) {
        deep += "        D::P(";
        for (int i = 0; i < 130; ++i) deep += std::string(i ? ", " : "") + (row == 130 ? "false" : i == row ? "true" : "_");
        deep += ") => 1\n";
    }
    const auto undecided = run({{"s.stone", deep + "    }\n}\n", false}});
    CHECK_MSG(undecided.size() == 1 && undecided[0].message.find("too large") != std::string::npos, listing(undecided));

    // Names chosen to share the low bits of an unseeded FNV-1a hash: at each place two blocks that lead to the same
    // low bits, so every combination of them collides.
    const auto low = [](std::uint64_t h, std::string_view text) {
        for (char ch : text) h = (h ^ static_cast<unsigned char>(ch)) * 0x100000001B3ull;
        return h;
    };
    std::vector<std::array<std::string, 2>> blocks;
    std::uint64_t state = low(0xCBF29CE484222325ull, "c");
    for (int place = 0; place < 16; ++place) {
        std::unordered_map<std::uint64_t, std::string> seen;
        for (std::uint32_t n = 0;; ++n) {
            std::string block;
            for (std::uint32_t v = n, i = 0; i < 4; ++i, v /= 26) block += static_cast<char>('a' + v % 26);
            const auto [at, fresh] = seen.emplace(low(state, block) & 0x3FFFF, block);
            if (fresh) continue;
            blocks.push_back({at->second, block});
            state = low(state, block);
            break;
        }
    }
    std::string colliding;
    for (std::uint32_t n = 0; n < 65'536; ++n) {
        std::string name = "c";
        for (std::size_t i = 0; i < blocks.size(); ++i) name += blocks[i][(n >> i) & 1];
        colliding += "fn " + name + "() {}\n";
    }
    quick("colliding names", colliding);

    std::string writes = "state S {\n";
    for (int i = 0; i < 30'000; ++i) writes += "    f" + std::to_string(i) + ": u32 = 0\n";
    writes += "}\nbehavior b(mut w: S) {\n    sync {\n";
    for (int i = 0; i < 30'000; ++i)
        writes += "        a" + std::to_string(i) + " => w.f" + std::to_string(i) + " = 1\n";
    quick("many arms on one state", writes + "    }\n}\n");
}
