#include <cstdlib>

#include "harness.hpp"
#include "stone/check.hpp"
#include "support.hpp"

namespace {

struct Failing {
    long allocations = 0;
    long fail_at = -1;
    long live = 0;
};

stone::Allocator failing_allocator(Failing& state) {
    return {[](void* context, void* block, std::size_t, std::size_t new_size) -> void* {
                auto& s = *static_cast<Failing*>(context);
                if (new_size == 0) {
                    if (block != nullptr) --s.live;
                    std::free(block);
                    return nullptr;
                }
                if (s.allocations++ == s.fail_at) return nullptr;
                if (block == nullptr) ++s.live;
                return std::realloc(block, new_size);
            },
            &state};
}

// Runs the whole pipeline on one allocator. True when everything succeeded.
bool pipeline(const std::string& source, stone::Allocator allocator, stone::ErrorCode& code) {
    auto tree = stone::parse(source, allocator);
    if (!tree) { code = tree.error().code; return false; }
    auto diagnostics = stone::diagnostics_json(*tree, "a.stone");
    if (!diagnostics) { code = diagnostics.error().code; return false; }
    auto text = stone::format(*tree);
    if (!text) { code = text.error().code; return false; }
    auto cards = stone::cards_json(*tree, "a.stone");
    if (!cards) { code = cards.error().code; return false; }
    auto edited = stone::apply_edits(std::move(*tree), "{\"edits\":[{\"op\":\"delete\",\"id\":\"r/1\"}]}");
    if (!edited) { code = edited.error().code; return false; }
    return true;
}

}  // namespace

STONE_TEST(memory, every_failed_allocation_is_reported) {
    const std::string source = support::golden("guard");
    constexpr long kMaxAllocations = 2000;
    for (long n = 0; n < kMaxAllocations; ++n) {
        Failing state;
        state.fail_at = n;
        stone::ErrorCode code = stone::ErrorCode::NotImplemented;
        const bool done = pipeline(source, failing_allocator(state), code);
        CHECK(state.live == 0);
        if (done) {
            CHECK(n > 0);
            CHECK(state.allocations <= n);  // success means no failure was swallowed
            return;
        }
        CHECK(code == stone::ErrorCode::OutOfMemory);
        if (code != stone::ErrorCode::OutOfMemory) return;
    }
    CHECK(!"the pipeline never succeeded");
}

STONE_TEST(memory, failed_allocations_in_edits_and_diagnostics) {
    const std::string source = support::golden("guard");
    const char* const edits =
        "{\"edits\":[{\"op\":\"insert\",\"list\":\"r/8/0\",\"index\":0,\"source\":\"wait 1s // n\"},"
        "{\"op\":\"set\",\"id\":\"r/8/0/0\",\"field\":\"duration\",\"value\":\"2s\"},"
        "{\"op\":\"set\",\"id\":\"r/8/0/0\",\"field\":\"title\",\"value\":\"t\"}]}";
    constexpr long kMaxAllocations = 4000;
    const auto sweep = [&](const auto& stage) {
        for (long n = 0; n < kMaxAllocations; ++n) {
            Failing state;
            state.fail_at = n;
            stone::ErrorCode code = stone::ErrorCode::NotImplemented;
            const bool done = stage(failing_allocator(state), code);
            CHECK(state.live == 0);
            if (done) {
                CHECK(state.allocations > 0 && state.allocations <= n);
                return;
            }
            CHECK(code == stone::ErrorCode::OutOfMemory);
            if (code != stone::ErrorCode::OutOfMemory) return;
        }
        CHECK(!"the stage never succeeded");
    };
    sweep([&](stone::Allocator allocator, stone::ErrorCode& code) {
        auto tree = stone::parse(source, allocator);
        if (!tree) return code = tree.error().code, false;
        auto edited = stone::apply_edits(std::move(*tree), edits);
        if (!edited) return code = edited.error().code, false;
        return true;
    });
    sweep([&](stone::Allocator allocator, stone::ErrorCode& code) {
        auto tree = stone::parse("const X: i32 = 1;\nfn f() {\n    g(&mut a, b as f32)\n    (\n", allocator);
        if (!tree) return code = tree.error().code, false;
        auto json = stone::diagnostics_json(*tree, "a.stone");
        if (!json) return code = json.error().code, false;
        return true;
    });
}

STONE_TEST(memory, input_size_is_limited) {
    const std::string huge(stone::kMaxSourceBytes + 1, ' ');
    auto tree = stone::parse(huge);
    CHECK(!tree);
    if (!tree) CHECK(tree.error().code == stone::ErrorCode::InputTooLarge);
}

STONE_TEST(memory, vec_grows_and_keeps_values) {
    stone::Vec<int> values;
    for (int i = 0; i < 1000; ++i) CHECK(values.push(i));
    CHECK(values.push(values[0]));
    CHECK(values.size() == 1001 && values[999] == 999 && values.back() == 0);
}

STONE_TEST(memory, json_reads_what_it_writes) {
    stone::json::Writer writer;
    writer.begin_object();
    writer.key("s");
    writer.string("a\"\\\n\t\x01\xC3\xA9");
    writer.key("a");
    writer.begin_array();
    writer.number(7);
    writer.boolean(true);
    writer.null();
    writer.end_array();
    writer.end_object();
    auto text = writer.take();
    REQUIRE(text);
    auto document = stone::json::parse(stone::view(*text));
    REQUIRE(document);
    CHECK(document->root().get("s").str() == "a\"\\\n\t\x01\xC3\xA9");
    CHECK(document->root().get("a").size() == 3);
    CHECK(document->root().get("a").at(0).number() == 7);
    auto unicode = stone::json::parse("\"\\u00e9\\ud83d\\ude00\"");
    REQUIRE(unicode);
    CHECK(unicode->root().str() == "\xC3\xA9\xF0\x9F\x98\x80");
    for (const char* bad : {"", "{", "[1,]", "{\"a\"}", "01", "\"\\ud800\"", "nul", "1 2", "\"\n\""})
        CHECK_MSG(!stone::json::parse(bad), bad);
    CHECK(!stone::json::parse(std::string(100'000, '[')));
}

STONE_TEST(memory, every_failed_allocation_in_the_checker_is_reported) {
    const std::string header = support::read_file(std::string(STONE_SOURCE_DIR) + "/tests/golden/host.stonehost");
    const std::string guard = support::golden("guard"), quest = support::golden("quest");
    // accepted scripts, then one with errors of several stages
    const std::string broken = "use core\nfn f(n: i32) -> f32 {\n    missing(n)\n}\nbehavior b() {\n    loop {\n    }\n}\n";
    for (int round = 0; round < 2; ++round) {
        const stone::SourceInput good[] = {{"h", header, true}, {"g", guard, false}, {"q", quest, false}};
        const stone::SourceInput bad[] = {{"h", header, true}, {"b", broken, false}};
        const std::span<const stone::SourceInput> inputs = round == 0 ? std::span(good) : std::span<const stone::SourceInput>(bad);
        bool finished = false;
        for (long n = 0; n < 20000 && !finished; ++n) {
            Failing state;
            state.fail_at = n;
            {
                auto module = stone::check(inputs, failing_allocator(state));
                if (!module) {
                    CHECK(module.error().code == stone::ErrorCode::OutOfMemory);
                } else {
                    auto report = stone::check_json(*module);
                    auto schema = stone::schema_json(*module);
                    if (report && schema && state.allocations <= n) finished = true;
                    else CHECK(state.allocations > n);  // a swallowed failure would show as success
                }
            }
            CHECK(state.live == 0);
            if (state.live != 0) return;
        }
        CHECK(finished);
    }
}
