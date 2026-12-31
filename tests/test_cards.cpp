#include <cstring>

#include "generator.hpp"
#include "harness.hpp"
#include "support.hpp"

namespace {

using stone::json::Ref;
using stone::json::Type;

struct Applied {
    bool ok = false;
    std::string source, inverse;
};

Applied apply_to(const std::string& source, const std::string& edits) {
    Applied out;
    auto tree = stone::parse(source);
    if (!tree) return out;
    auto result = stone::apply_edits(std::move(*tree), edits);
    if (!result) return out;
    out = {true, support::text_of(result->source), support::text_of(result->inverse)};
    return out;
}

std::string cards_of(const std::string& source) {
    auto tree = stone::parse(source);
    if (!tree) return {};
    auto json = stone::cards_json(*tree, "a.stone");
    return json ? support::text_of(*json) : std::string();
}

template <class F>
void walk(Ref value, const F& visit) {
    visit(value);
    if (value.type() == Type::Object || value.type() == Type::Array)
        for (Ref child = value.first(); child; child = child.next()) walk(child, visit);
}

// The first card of the given type, anywhere.
Ref find_card(Ref root, std::string_view type) {
    Ref found;
    walk(root, [&](Ref v) {
        if (!found && v.type() == Type::Object && v.get("card").str() == type) found = v;
    });
    return found;
}

struct Targets {
    std::vector<std::string> elements;                        // ids that can be deleted
    std::vector<std::string> lists;                           // ids that take an insert
    std::vector<std::string> arm_lists;                       // race and sync lists
    std::vector<std::pair<std::string, std::string>> fields;  // id, field
};

Targets targets_of(Ref root) {
    Targets t;
    walk(root, [&](Ref v) {
        if (v.type() != Type::Object) return;
        const std::string id(v.get("id").str());
        if (!id.empty() && v.get("card").str() != "step") t.elements.push_back(id);
        if (v.get("list").type() == Type::String) t.lists.emplace_back(v.get("list").str());
        if (v.get("card").str() == "race" || v.get("card").str() == "sync") t.arm_lists.emplace_back(v.get("arms").str());
        if (!id.empty())
            for (Ref f = v.get("fields").first(); f; f = f.next()) t.fields.emplace_back(id, std::string(f.key()));
    });
    return t;
}

void expect_round_trip(const std::string& source, const std::string& edit, bool must_apply) {
    const std::string request = "{\"edits\":[" + edit + "]}";
    const Applied forward = apply_to(source, request);
    if (!forward.ok) {
        CHECK_MSG(!must_apply, edit + "\n" + source);
        return;
    }
    const Applied back = apply_to(forward.source, forward.inverse);
    CHECK_MSG(back.ok, edit + "\ninverse " + forward.inverse + "\n" + forward.source);
    CHECK_MSG(back.source == source, edit + "\ninverse " + forward.inverse + "\n" + forward.source + "\n---\n" + back.source);
}

const char* replacement(const std::string& field) {
    if (field == "duration" || field == "every") return "777ms";
    if (field == "call") return "zz()";
    if (field == "event") return "Zz(self)";
    if (field == "target") return "self.zz.y";
    if (field == "pattern") return "Zz(_)";
    if (field.rfind("condition", 0) == 0) return "zz";
    return "zz";
}

void round_trip_everything(const std::string& source) {
    auto document = stone::json::parse(cards_of(source));
    REQUIRE(document);
    const Targets t = targets_of(document->root());
    const int before = harness::failures();
    auto healthy = [&] { return harness::failures() == before; };
    for (const auto& id : t.elements) {
        if (!healthy()) return;
        expect_round_trip(source, "{\"op\":\"delete\",\"id\":" + support::quote(id) + "}", true);
    }
    for (const auto& list : t.lists)
        for (const char* index : {"0", "-1"}) {  // -1 appends
            if (!healthy()) return;
            expect_round_trip(source,
                              "{\"op\":\"insert\",\"list\":" + support::quote(list) + ",\"index\":" + index +
                                  ",\"source\":\"wait 1s // new\",\"blank_before\":true}",
                              list != "r");
        }
    for (const auto& list : t.arm_lists) {
        if (!healthy()) return;
        expect_round_trip(source, "{\"op\":\"insert\",\"list\":" + support::quote(list) + ",\"index\":0,\"source\":\"zz => wait 1s\"}", true);
    }
    for (const auto& [id, field] : t.fields) {
        if (!healthy()) return;
        expect_round_trip(source, "{\"op\":\"set\",\"id\":" + support::quote(id) + ",\"field\":" + support::quote(field) +
                                      ",\"value\":" + support::quote(replacement(field)) + "}", true);
    }
}

}  // namespace

STONE_TEST(cards, guard_has_the_b8_cards) {
    auto document = stone::json::parse(cards_of(support::golden("guard")));
    REQUIRE(document);
    const Ref root = document->root();
    CHECK(root.get("version").number() == 1);
    CHECK(root.get("params").size() == 4);
    CHECK(root.get("params").at(0).get("name").str() == "PATROL_SPEED");
    CHECK(root.get("params").at(0).get("value").str() == "2.0");
    CHECK(root.get("params").at(0).get("range").at(1).str() == "8.0");
    for (const char* type : {"loop", "match", "race", "sync", "wait", "if", "return", "step"})
        CHECK_MSG(static_cast<bool>(find_card(root, type)), type);
    const Ref match = [&] {
        Ref found;
        walk(root, [&](Ref v) {
            if (!found && v.type() == Type::Object && v.get("diagram")) found = v;
        });
        return found;
    }();
    REQUIRE(match);
    const Ref diagram = match.get("diagram");
    CHECK(diagram.get("states").size() == 4);
    std::string transitions;
    for (Ref t = diagram.get("transitions").first(); t; t = t.next())
        transitions += std::string(t.get("from").str()) + ">" + std::string(t.get("to").str()) + " ";
    CHECK_MSG(transitions == "Patrol>Chase Chase>Patrol Chase>Search Chase>Return Search>Chase Search>Patrol Return>Patrol ",
              transitions);
}

STONE_TEST(cards, undeterminable_target_is_any) {
    const std::string json = cards_of(
        "enum M { A, B }\nstate S {\n    mode: M\n}\nflow f(mut st: S) {\n    loop {\n        match st.mode {\n"
        "            M::A => st.mode = pick()\n            M::B => wait 1s\n        }\n    }\n}\n");
    CHECK_MSG(json.find("\"transitions\":[{\"from\":\"A\",\"to\":\"any\"}]") != std::string::npos, json);
}

STONE_TEST(cards, quest_titles_checkpoints_and_result_lanes) {
    const std::string json = cards_of(support::golden("quest"));
    auto document = stone::json::parse(json);
    REQUIRE(document);
    const Ref root = document->root();
    CHECK(json.find("\"Praat met Mara\"") != std::string::npos);
    CHECK(json.find("\"Daarna is de smid verplaatst\"") != std::string::npos);
    CHECK(json.find("\"resolved\":\"10min\"") != std::string::npos);
    const Ref checkpoint = find_card(root, "checkpoint");
    CHECK(checkpoint.get("fields").get("name").str() == "search");
    const Ref match = find_card(root, "match");
    REQUIRE(match);
    CHECK(match.get("lanes").size() == 3);
    CHECK(match.get("lanes").at(0).get("result").str() == "ok");
    CHECK(match.get("lanes").at(1).get("result").str() == "err");
    CHECK(match.get("fields").get("subject").str() == "wait pay(q.player, 200)");
}

STONE_TEST(cards, an_annotated_statement_heads_its_own_step) {
    auto document = stone::json::parse(cards_of(
        "flow f() {\n    a()\n    @card(\"Two\")\n    b()\n    c()\n}\n"));
    REQUIRE(document);
    const Ref cards = document->root().get("items").at(0).get("body").get("cards");
    CHECK(cards.size() == 2);
    CHECK(cards.at(1).get("title").str() == "Two");
    CHECK(cards.at(1).get("statements").size() == 2);
    CHECK(cards_of(support::golden("quest")).find("\"title\":\"Afronding\"") != std::string::npos);
}

STONE_TEST(cards, if_let_result_and_hold) {
    auto document = stone::json::parse(cards_of(
        "flow f() {\n    if let Ok(v) = wait pay(a, 2) {\n        g(v)\n    } else {\n        h()\n    }\n"
        "    hold self.x.y = 1\n}\n"));
    REQUIRE(document);
    const Ref branch = find_card(document->root(), "if_let");
    REQUIRE(branch);
    CHECK(branch.get("fields").get("value").str() == "wait pay(a, 2)");
    CHECK(branch.get("lanes").at(0).get("result").str() == "ok");
    CHECK(branch.get("lanes").at(1).get("result").str() == "err");
    CHECK(find_card(document->root(), "hold").get("fields").get("target").str() == "self.x.y");
}

STONE_TEST(cards, a_note_needs_a_title) {
    const std::string source = "flow f() {\n    @card(\"T\", note: \"N\")\n    wait 1s\n}\n";
    CHECK(!apply_to(source, R"~({"edits":[{"op":"set","id":"r/0/0/0","field":"title","value":null}]})~").ok);
    CHECK(!apply_to("flow f() {\n    wait 1s\n}\n", R"~({"edits":[{"op":"set","id":"r/0/0/0","field":"note","value":"N"}]})~").ok);
}

STONE_TEST(cards, comments_belong_to_the_next_statement) {
    auto document = stone::json::parse(cards_of("flow f() {\n    // why\n    wait 1s\n}\n"));
    REQUIRE(document);
    const Ref wait = find_card(document->root(), "wait");
    CHECK(wait.get("comments").at(0).str() == "// why");
    CHECK(wait.get("fields").get("duration").str() == "1s");
}

STONE_TEST(cards, system_is_one_closed_card) {
    auto document = stone::json::parse(
        cards_of("system regen(mut h: Health, r: Regen) reads(self.X) {\n    h.hp = r.rate\n}\n"));
    REQUIRE(document);
    const Ref item = document->root().get("items").at(0);
    CHECK(item.get("kind").str() == "system");
    CHECK(item.get("closed").boolean());
    CHECK(item.get("name").str() == "regen");
    CHECK(item.get("params").size() == 2);
    CHECK(item.get("effects").get("reads").at(0).str() == "self.X");
    CHECK(!item.get("body"));
}

STONE_TEST(cards, statements_without_wait_form_one_step) {
    auto document = stone::json::parse(cards_of(
        "behavior b() {\n    a = 1\n    for i in 0..3 {\n        f(i)\n    }\n    g()\n    wait 1s\n    h()\n}\n"));
    REQUIRE(document);
    const Ref cards = document->root().get("items").at(0).get("body").get("cards");
    CHECK(cards.size() == 3);
    CHECK(cards.at(0).get("card").str() == "step");
    CHECK(cards.at(0).get("statements").size() == 3);
    CHECK(cards.at(1).get("card").str() == "wait");
    CHECK(cards.at(2).get("card").str() == "step");
}

STONE_TEST(cards, edit_changes_text_through_the_tree) {
    const std::string source = "behavior b() {\n    // why\n    wait 1s // now\n}\n";
    const Applied edited = apply_to(source, "{\"edits\":[{\"op\":\"set\",\"id\":\"r/0/0/0\",\"field\":\"duration\",\"value\":\"2s\"}]}");
    CHECK(edited.ok);
    CHECK_MSG(edited.source == "behavior b() {\n    // why\n    wait 2s // now\n}\n", edited.source);
    const Applied deleted = apply_to(source, "{\"edits\":[{\"op\":\"delete\",\"id\":\"r/0/0/0\"}]}");
    CHECK(deleted.ok);
    CHECK_MSG(deleted.source == "behavior b() {}\n", deleted.source);
}

STONE_TEST(cards, refuses_edits_that_change_structure) {
    const std::string source = "behavior b() {\n    x = y * 2\n    wait 1s\n}\n";
    const char* const refused[] = {
        "{\"edits\":[{\"op\":\"set\",\"id\":\"r/0/0/1\",\"field\":\"duration\",\"value\":\"1s\\n    boom()\"}]}",
        "{\"edits\":[{\"op\":\"set\",\"id\":\"r/0/0/1\",\"field\":\"duration\",\"value\":\"1s }\"}]}",
        "{\"edits\":[{\"op\":\"set\",\"id\":\"r/0/0/1\",\"field\":\"duration\",\"value\":\"1s // x\"}]}",
        "{\"edits\":[{\"op\":\"insert\",\"list\":\"r/0/0\",\"index\":0,\"source\":\"a\\nb\"}]}",
        "{\"edits\":[{\"op\":\"insert\",\"list\":\"r/0/0\",\"index\":9,\"source\":\"a\"}]}",
        "{\"edits\":[{\"op\":\"delete\",\"id\":\"r/7\"}]}",
        "{\"edits\":[{\"op\":\"nope\"}]}",
        "{\"edits\":",
    };
    for (const char* edits : refused) CHECK_MSG(!apply_to(source, edits).ok, edits);
    // Text that is fine as an expression but not in this position: rule 1 and `every`.
    const std::string branch = "behavior b() {\n    if y {}\n    wait until y\n}\n";
    CHECK(!apply_to(branch, "{\"edits\":[{\"op\":\"set\",\"id\":\"r/0/0/0\",\"field\":\"condition\",\"value\":\"x == P { a: 1 }\"}]}").ok);
    CHECK(apply_to(branch, "{\"edits\":[{\"op\":\"set\",\"id\":\"r/0/0/0\",\"field\":\"condition\",\"value\":\"x == (P { a: 1 })\"}]}").ok);
    CHECK(!apply_to(branch, "{\"edits\":[{\"op\":\"set\",\"id\":\"r/0/0/1\",\"field\":\"condition\",\"value\":\"y every 1s\"}]}").ok);
}

namespace {

// Applies `edits` and expects `expected`; the inverse must give `source` back.
void expect_edit(const std::string& source, const std::string& edits, const std::string& expected) {
    const Applied forward = apply_to(source, "{\"edits\":[" + edits + "]}");
    CHECK_MSG(forward.ok, edits);
    if (!forward.ok) return;
    CHECK_MSG(forward.source == expected, edits + "\n" + forward.source);
    const Applied back = apply_to(forward.source, forward.inverse);
    CHECK_MSG(back.ok && back.source == source, edits + "\ninverse " + forward.inverse + "\n" + back.source);
}

}  // namespace

STONE_TEST(cards, removes_and_adds_optional_fields) {
    const std::string every = "flow f() {\n    wait until a every 1s\n}\n";
    expect_edit(every, R"~({"op":"set","id":"r/0/0/0","field":"every","value":null})~", "flow f() {\n    wait until a\n}\n");
    expect_edit("flow f() {\n    wait until a\n}\n", R"~({"op":"set","id":"r/0/0/0","field":"every","value":"1s"})~", every);
    const std::string titled = "flow f() {\n    @card(\"T \\\"q\\\"\", note: \"N\")\n    wait 1s\n}\n";
    expect_edit(titled, R"~({"op":"set","id":"r/0/0/0","field":"note","value":null})~",
                "flow f() {\n    @card(\"T \\\"q\\\"\")\n    wait 1s\n}\n");
    expect_edit(titled, R"~({"op":"set","id":"r/0/0/0","field":"title","value":"U"})~",
                "flow f() {\n    @card(\"U\", note: \"N\")\n    wait 1s\n}\n");
    expect_edit("flow f() {\n    wait 1s\n}\n", R"~({"op":"set","id":"r/0/0/0","field":"title","value":"A"})~",
                "flow f() {\n    @card(\"A\")\n    wait 1s\n}\n");
}

STONE_TEST(cards, edits_the_parameter_table) {
    const std::string source = "@range(1.0, 8.0) let SPEED: f32 = 2.0\n";
    expect_edit(source, R"~({"op":"set","id":"r/0","field":"value","value":"3.5"})~", "@range(1.0, 8.0) let SPEED: f32 = 3.5\n");
    expect_edit(source, R"~({"op":"set","id":"r/0","field":"min","value":"0.5"})~", "@range(0.5, 8.0) let SPEED: f32 = 2.0\n");
    expect_edit(source, R"~({"op":"set","id":"r/0","field":"max","value":"9.0"})~", "@range(1.0, 9.0) let SPEED: f32 = 2.0\n");
}

STONE_TEST(cards, several_edits_apply_in_order_or_not_at_all) {
    const std::string source = "flow f() {\n    a()\n    wait 1s\n    wait 2s\n}\n";
    // ids are positions at the time the edit applies
    expect_edit(source, R"~({"op":"delete","id":"r/0/0/0"},{"op":"set","id":"r/0/0/1","field":"duration","value":"3s"})~",
                "flow f() {\n    wait 1s\n    wait 3s\n}\n");
    expect_edit(source, R"~({"op":"insert","list":"r/0/0","index":0,"source":"b()"},{"op":"delete","id":"r/0/0/3"})~",
                "flow f() {\n    b()\n    a()\n    wait 1s\n}\n");
    CHECK(!apply_to(source, R"~({"edits":[{"op":"delete","id":"r/0/0/0"},{"op":"delete","id":"r/0/0/9"}]})~").ok);
}

STONE_TEST(cards, comments_before_a_closing_brace_stay_last) {
    const std::string source = "flow f() {\n    a()\n\n    // dangling\n}\n";
    expect_edit(source, R"~({"op":"insert","list":"r/0/0","index":-1,"source":"wait 1s"})~",
                "flow f() {\n    a()\n    wait 1s\n\n    // dangling\n}\n");
    expect_edit(source, R"~({"op":"delete","id":"r/0/0/0"})~", "flow f() {\n    // dangling\n}\n");
}

STONE_TEST(cards, arm_without_braces_is_the_card) {
    const std::string source = "flow f() {\n    race {\n        a => wait 1s\n        b => wait 2s\n    }\n}\n";
    auto document = stone::json::parse(cards_of(source));
    REQUIRE(document);
    const Ref race = find_card(document->root(), "race");
    REQUIRE(race);
    CHECK(race.get("arms").str() == "r/0/0/0/0");
    CHECK(race.get("lanes").at(0).get("list").type() == Type::Null);
    CHECK(race.get("lanes").at(0).get("cards").at(0).get("id").str() == "r/0/0/0/0/0");
    expect_edit(source, R"~({"op":"delete","id":"r/0/0/0/0/0"})~", "flow f() {\n    race {\n        b => wait 2s\n    }\n}\n");
}

STONE_TEST(cards, else_if_conditions_have_their_own_fields) {
    const std::string source = "flow f() {\n    if a {\n        wait 1s\n    } else if b {\n        wait 2s\n    }\n}\n";
    expect_edit(source, R"~({"op":"set","id":"r/0/0/0","field":"condition_2","value":"c"})~",
                "flow f() {\n    if a {\n        wait 1s\n    } else if c {\n        wait 2s\n    }\n}\n");
}

STONE_TEST(cards, refuses_a_tree_with_syntax_errors) {
    auto tree = stone::parse("behavior b( { wait");
    REQUIRE(tree);
    auto cards = stone::cards_json(*tree, "a.stone");
    CHECK(!cards && cards.error().code == stone::ErrorCode::Syntax);
    auto edited = stone::apply_edits(std::move(*tree), R"~({"edits":[]})~");
    CHECK(!edited && edited.error().code == stone::ErrorCode::Syntax);
}

STONE_TEST(cards, round_trip_on_the_examples) {
    for (const char* name : support::kExamples) round_trip_everything(support::golden(name));
}

STONE_TEST(cards, round_trip_on_generated_scripts) {
    const int before = harness::failures();
    for (std::uint64_t seed = 0; seed < 200 && harness::failures() == before; ++seed) {
        bool ok = false;
        const std::string source = support::formatted(support::generate_script(seed), &ok);
        REQUIRE(ok);
        round_trip_everything(source);
    }
}
