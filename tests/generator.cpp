#include "generator.hpp"

#include <iterator>

namespace support {
namespace {

class Generator {
public:
    explicit Generator(std::uint64_t seed) : state_(seed * 0x9E3779B97F4A7C15ull + 1) {}

    std::string script() {
        out_ += "use core, ai\n";
        const int items = 3 + below(6);
        for (int i = 0; i < items; ++i) {
            if (chance(70)) out_ += "\n";
            leading_comment("");
            item();
        }
        leading_comment("");
        return out_;
    }

private:
    std::uint64_t next() {
        state_ ^= state_ << 13;
        state_ ^= state_ >> 7;
        state_ ^= state_ << 17;
        return state_;
    }
    int below(int n) { return static_cast<int>(next() % static_cast<std::uint64_t>(n)); }
    bool chance(int percent) { return below(100) < percent; }

    template <std::size_t N>
    const char* pick(const char* const (&items)[N]) { return items[below(static_cast<int>(N))]; }

    std::string comment() { return "// c" + std::to_string(++comments_) + (chance(20) ? " \"x\" { (" : ""); }
    void leading_comment(const std::string& indent) {
        while (chance(15)) out_ += indent + comment() + "\n";
    }
    void end_line() {
        if (chance(12)) out_ += (chance(50) ? " " : "   ") + comment();
        out_ += "\n";
    }
    std::string space() { return chance(10) ? "   " : " "; }
    // A place where a newline is allowed but not required.
    std::string soft_break(bool comments = true) {
        if (comments && chance(4)) return " " + comment() + "\n        ";
        return chance(8) ? "\n        " : "";
    }

    std::string name() {
        static const char* const names[] = {"a", "b", "hp", "speed", "target", "goal", "dir", "route", "on", "tick", "st"};
        return pick(names);
    }
    std::string type(int depth) {
        static const char* const plain[] = {"bool", "i32", "u32", "f32", "Vec3", "Duration", "EntityId", "Route", "str<32>"};
        if (depth > 1 || chance(60)) return pick(plain);
        switch (below(3)) {
            case 0: return "Option<" + type(depth + 1) + ">";
            case 1: return "Result<" + type(depth + 1) + ", " + type(depth + 1) + ">";
            default: return "List<" + type(depth + 1) + ", " + std::to_string(1 + below(8)) + ">";
        }
    }
    std::string literal() {
        static const char* const literals[] = {"0",     "1",    "42",    "1.5",  "0.25",  "250ms", "1.5s",
                                               "10min", "90deg", "true", "false", "\"hi\"", "\"a \\\"b\\\"\""};
        return pick(literals);
    }
    std::string primary(int depth, bool structs) {
        if (depth > 2) return chance(50) ? literal() : name();
        switch (below(12)) {
            case 0: return literal();
            case 1: return name();
            case 2: return "Mode::Patrol";
            case 3: return "self." + name();
            case 4: return name() + "." + name() + "()";
            case 5: return name() + "(" + soft_break() + expr(depth + 1) + "," + space() + soft_break() + expr(depth + 1) + ")";
            case 6: return name() + "[" + soft_break() + expr(depth + 1) + "]";
            case 7: return "(" + soft_break() + expr(depth + 1) + soft_break() + ")";
            case 8: return "[" + expr(depth + 1) + "," + space() + expr(depth + 1) + "]";
            case 9: return structs ? "Vec3 { x: " + expr(depth + 1) + ", y: 0.0 }" : name();
            case 10: return (chance(50) ? "!" : "-") + name();
            default: return "f(mut " + name() + ", Some(" + name() + "))";
        }
    }
    std::string expr(int depth, bool structs = true) {
        std::string out = primary(depth, structs);
        static const char* const math[] = {"+", "-", "*", "/", "%"};
        while (depth < 2 && chance(20)) out += space() + pick(math) + space() + soft_break(false) + primary(depth + 1, structs);
        return out;
    }
    std::string condition() {
        static const char* const comparisons[] = {"<", "<=", ">", ">=", "==", "!="};
        std::string out = expr(1, false) + " " + pick(comparisons) + " " + expr(1, false);
        if (chance(20)) out += std::string(chance(50) ? " && " : " || ") + soft_break(false) + name();
        return out;
    }
    std::string wait() {
        switch (below(7)) {
            case 0: return "wait " + std::to_string(1 + below(900)) + "ms";
            case 1: return "wait tick";
            case 2: return "wait forever";
            case 3: return "wait until " + condition() + (chance(50) ? " every 200ms" : "");
            case 4: return "wait some self.Perception.target" + std::string(chance(50) ? " every 1s" : "");
            case 5: return "wait on Pressed(self, Action::Dash)";
            default: return "wait move_to(" + expr(1) + ", " + name() + ")";
        }
    }
    std::string pattern(int depth) {
        static const char* const simple[] = {"_", "1", "x", "Mode::Patrol", "None", "\"k\""};
        if (depth > 1 || chance(60)) return pick(simple);
        return std::string(chance(50) ? "Ok(" : "Mode::Chase(") + pattern(depth + 1) + ")";
    }

    void block(const std::string& indent, int depth) {
        out_ += "{";
        end_line();
        const std::string inner = indent + (chance(90) ? "    " : "  ");
        const int statements = depth > 2 ? 1 : below(4);
        for (int i = 0; i < statements; ++i) {
            if (chance(12)) out_ += "\n";
            leading_comment(inner);
            out_ += inner;
            statement(inner, depth + 1);
            end_line();
        }
        leading_comment(inner);
        out_ += indent + "}";
    }
    void arms(const std::string& indent, int depth, bool is_match) {
        out_ += "{";
        end_line();
        const std::string inner = indent + "    ";
        const int count = 1 + below(3);
        for (int i = 0; i < count; ++i) {
            leading_comment(inner);
            out_ += inner + (is_match ? pattern(0) : "arm" + std::to_string(i)) + " => ";
            switch (depth > 2 ? 0 : below(4)) {
                case 0: out_ += expr(1); break;
                case 1: out_ += wait(); break;
                case 2: out_ += "return " + name(); break;
                default: block(inner, depth + 1); break;
            }
            if (chance(10)) out_ += ",";
            end_line();
        }
        out_ += indent + "}";
    }
    void statement(const std::string& indent, int depth) {
        static const char* const assign[] = {"=", "+=", "-=", "*=", "/="};
        switch (below(depth > 2 ? 8 : 16)) {
            case 0: out_ += "let " + std::string(chance(30) ? "mut " : "") + name() + " = " + expr(0); break;
            case 1: out_ += "st." + name() + space() + pick(assign) + space() + soft_break(false) + expr(0); break;
            case 2: out_ += name() + "(" + expr(1) + ")"; break;
            case 3: out_ += wait(); break;
            case 4: out_ += "hold self.Velocity.linear = " + expr(0); break;
            case 5: out_ += chance(50) ? "return " + expr(0) : "return"; break;
            case 6: out_ += chance(50) ? "break" : "continue"; break;
            case 7: out_ += "let _ = " + name() + "()"; break;
            case 8:
                out_ += "if " + condition() + " ";
                block(indent, depth);
                if (chance(40)) {
                    if (chance(15)) out_ += " " + comment() + "\n" + indent + "else ";
                    else out_ += chance(50) ? " else " : "\n" + indent + "else ";
                    if (chance(30)) { out_ += "if " + condition() + " "; block(indent, depth); }
                    else block(indent, depth);
                }
                break;
            case 9:
                out_ += "if let Some(t) = " + name() + " ";
                block(indent, depth);
                break;
            case 10: out_ += "match " + (chance(20) ? std::string("wait f") : name()) + "() "; arms(indent, depth, true); break;
            case 11:
                out_ += std::string(chance(40) ? "st.mode = " : "") + "race ";
                arms(indent, depth, false);
                break;
            case 12: out_ += "sync "; arms(indent, depth, false); break;
            case 13: out_ += "loop "; block(indent, depth); break;
            case 14: out_ += "while " + condition() + " "; block(indent, depth); break;
            default: out_ += "for i in 0..n "; block(indent, depth); break;
        }
    }
    std::string effects() {
        std::string out;
        static const char* const clauses[] = {"reads(self.Transform, any.Transform)", "writes(self.Velocity)",
                                              "emits(damage, alert_allies)"};
        bool first = true;
        for (const char* clause : clauses) {
            if (!chance(50)) continue;
            out += first || chance(50) ? "\n    " : " ";
            out += clause;
            first = false;
        }
        return out.empty() ? " " : out + "\n";
    }
    void item() {
        const std::string n = std::to_string(++items_);
        switch (below(8)) {
            case 0:
                if (chance(50)) out_ += chance(50) ? "@range(1.0, 8.0) " : "@range(1.0, 8.0)\n";
                out_ += "let P" + n + ": " + type(0) + " = " + expr(0);
                break;
            case 1:
                if (chance(50)) {
                    out_ += "enum E" + n + " { A, B(Vec3), C }";
                } else {
                    out_ += "enum E" + n + " {\n    @label(\"k\") A";
                    end_line();
                    leading_comment("    ");
                    out_ += "    B(EntityId, u32)\n}";
                }
                break;
            case 2:
                out_ += "struct S" + n + " {\n    a: " + type(0);
                end_line();
                leading_comment("    ");
                out_ += "    b: f32 = 1.0\n}";
                break;
            case 3:
                out_ += "state T" + n + " {";
                end_line();
                out_ += "    next: u32 = 0\n";
                leading_comment("    ");
                out_ += "    invariant next < route.points.len()\n}";
                break;
            case 4:
                out_ += std::string(chance(30) ? "pub " : "") + "fn f" + n + "(x: f32," + space() + soft_break() + "mut y: " + type(0) + ") -> f32";
                if (chance(30)) out_ += "\n    requires x > 0.0\n    ensures x >= 0.0\n";
                else out_ += " ";
                block("", 0);
                break;
            case 5:
                out_ += "system s" + n + "(mut h: Health, r: Regen) ";
                block("", 3);
                break;
            default:
                if (chance(30)) out_ += "@card(\"Titel\", note: \"n\")\n";
                out_ += std::string(chance(70) ? "behavior b" : "flow w") + n + "(mut st: Guard)" + effects();
                if (chance(30)) {
                    out_ += "{\n    checkpoint start\n    loop ";
                    block("    ", 1);
                    out_ += "\n}";
                } else {
                    block("", 0);
                }
                break;
        }
        end_line();
    }

    std::uint64_t state_;
    std::string out_;
    int comments_ = 0;
    int items_ = 0;
};

}  // namespace

std::string generate_script(std::uint64_t seed) { return Generator(seed).script(); }

}  // namespace support
