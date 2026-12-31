// `check --format=agent`: compact JSON, byte spans plus 1-based line and byte column.
#include "stone/json.hpp"
#include "stone/syntax.hpp"

namespace stone {
namespace {

// Offsets at which a line starts.
[[nodiscard]] bool line_starts(std::string_view source, Vec<std::uint32_t>& starts) {
    if (!starts.push(0)) return false;
    for (std::size_t i = 0; i < source.size(); ++i)
        if (source[i] == '\n' && !starts.push(static_cast<std::uint32_t>(i + 1))) return false;
    return true;
}

void span(json::Writer& out, const Vec<std::uint32_t>& starts, std::uint32_t from, std::uint32_t to) {
    std::size_t low = 0, high = starts.size();
    while (high - low > 1) {
        const std::size_t middle = (low + high) / 2;
        (starts[middle] <= from ? low : high) = middle;
    }
    out.begin_object();
    out.key("start"), out.number(from);
    out.key("end"), out.number(to);
    out.key("line"), out.number(low + 1);
    out.key("col"), out.number(from - starts[low] + 1);
    out.end_object();
}

}  // namespace

Expected<Text> diagnostics_json(const Tree& tree, std::string_view file_name) {
    Vec<std::uint32_t> starts(tree.text.allocator());
    if (!line_starts(tree.source(), starts)) return kOutOfMemory;
    const std::string_view strings = view(tree.strings);
    json::Writer out(tree.text.allocator());
    out.begin_object();
    out.key("file"), out.string(file_name);
    out.key("ok"), out.boolean(!tree.has_errors());
    out.key("errors"), out.begin_array();
    for (const Diagnostic& d : tree.diagnostics) {
        out.begin_object();
        out.key("code"), out.string(d.code);
        out.key("message"), out.string(strings.substr(d.message_start, d.message_length));
        out.key("span"), span(out, starts, d.start, d.end);
        out.key("declared_at");
        if (d.declared_end > d.declared_start) span(out, starts, d.declared_start, d.declared_end);
        else out.null();
        out.key("fix");
        if (d.confidence != nullptr) {
            out.begin_object();
            out.key("replace_with"), out.string(strings.substr(d.replace_start, d.replace_length));
            out.key("confidence"), out.string(d.confidence);
            out.end_object();
        } else {
            out.null();
            out.key("hint"), out.string(d.hint != nullptr ? d.hint : "correct the line this points at");
        }
        out.end_object();
    }
    out.end_array();
    out.end_object();
    return out.take();
}

}  // namespace stone
