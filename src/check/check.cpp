// Entry point, diagnostics and the JSON views of a checked module.
#include <new>

#include "internal.hpp"
#include "stone/json.hpp"

namespace stone {

CheckedModule::~CheckedModule() {
    for (CheckedFile* file : files) {
        file->~CheckedFile();
        allocator.reallocate(allocator.context, file, sizeof(CheckedFile), 0);
    }
}

namespace checking {

void Checker::report(const char* code, Place at, std::initializer_list<std::string_view> message, Fix fix,
                     const char* hint, Place declared) {
    CheckDiagnostic d{};
    d.code = code;
    d.file = at.file, d.start = at.start, d.end = at.end;
    d.declared_file = declared.file, d.declared_start = declared.start, d.declared_end = declared.end;
    TextOut out{m.strings};
    d.message_start = static_cast<std::uint32_t>(m.strings.size());
    for (std::string_view part : message) out.put(part);
    d.message_length = static_cast<std::uint32_t>(m.strings.size()) - d.message_start;
    if (fix.confidence != nullptr) {
        d.fix_start = fix.start, d.fix_end = fix.end;
        d.replace_start = static_cast<std::uint32_t>(m.strings.size());
        out.put(fix.text);
        d.replace_length = static_cast<std::uint32_t>(m.strings.size()) - d.replace_start;
        d.confidence = fix.confidence;
    }
    d.hint = hint;
    if (out.failed || !m.diagnostics.push(d) ||
        !error_index.add(std::uint64_t{at.file} << 32 | at.start, static_cast<std::uint32_t>(m.diagnostics.size() - 1)))
        oom = true;
}

bool Checker::has_error_at(std::uint32_t file, std::uint32_t start) const {
    return error_index.any(std::uint64_t{file} << 32 | start, [](std::uint32_t) { return true; });
}

}  // namespace checking

namespace {

bool add_file(CheckedModule& m, std::string_view name, const SourceInput& input) {
    void* block = m.allocator.reallocate(m.allocator.context, nullptr, 0, sizeof(CheckedFile));
    if (block == nullptr) return false;
    auto* file = new (block) CheckedFile(m.allocator);
    if (!m.files.push(file)) {
        file->~CheckedFile();
        m.allocator.reallocate(m.allocator.context, block, sizeof(CheckedFile), 0);
        return false;
    }
    file->name = name;
    file->header = input.header;
    auto tree = input.header ? parse_header(input.text, m.allocator) : parse(input.text, m.allocator);
    if (!tree) return false;
    file->tree = std::move(*tree);
    return true;
}

// Syntax errors become the module's diagnostics; nothing else is checked then.
bool take_syntax_errors(CheckedModule& m) {
    for (std::size_t f = 0; f < m.files.size(); ++f) {
        const Tree& tree = m.files[f]->tree;
        for (const Diagnostic& s : tree.diagnostics) {
            const std::string_view strings = view(tree.strings);
            CheckDiagnostic d{};
            d.code = s.code;
            d.file = d.declared_file = static_cast<std::uint32_t>(f);
            d.start = s.start, d.end = s.end;
            d.declared_start = s.declared_start, d.declared_end = s.declared_end;
            TextOut out{m.strings};
            d.message_start = static_cast<std::uint32_t>(m.strings.size());
            out.put(strings.substr(s.message_start, s.message_length));
            d.message_length = s.message_length;
            if (s.confidence != nullptr) {
                d.fix_start = s.start, d.fix_end = s.end;
                d.replace_start = static_cast<std::uint32_t>(m.strings.size());
                out.put(strings.substr(s.replace_start, s.replace_length));
                d.replace_length = s.replace_length;
                d.confidence = s.confidence;
            }
            d.hint = s.hint;
            if (out.failed || !m.diagnostics.push(d)) return false;
        }
    }
    return true;
}

struct Lines {
    explicit Lines(Allocator allocator) : starts(allocator), first(allocator) {}
    Vec<std::uint32_t> starts;  // line starts of all files, one after another
    Vec<std::uint32_t> first;   // index into `starts` per file, and one past the last

    bool build(const CheckedModule& m) {
        for (const CheckedFile* file : m.files) {
            if (!first.push(static_cast<std::uint32_t>(starts.size())) || !starts.push(0)) return false;
            const std::string_view source = file->tree.source();
            for (std::size_t i = 0; i < source.size(); ++i)
                if (source[i] == '\n' && !starts.push(static_cast<std::uint32_t>(i + 1))) return false;
        }
        return first.push(static_cast<std::uint32_t>(starts.size()));
    }

    void span(json::Writer& out, std::uint32_t file, std::uint32_t from, std::uint32_t to, std::string_view name) const {
        std::size_t low = first[file], high = first[file + 1];
        while (high - low > 1) {
            const std::size_t middle = (low + high) / 2;
            (starts[middle] <= from ? low : high) = middle;
        }
        out.begin_object();
        if (!name.empty()) out.key("file"), out.string(name);
        out.key("start"), out.number(from);
        out.key("end"), out.number(to);
        out.key("line"), out.number(low - first[file] + 1);
        out.key("col"), out.number(from - starts[low] + 1);
        out.end_object();
    }
};

const char* routine_kind(DeclKind k) {
    switch (k) {
        case DeclKind::Fn: return "fn";
        case DeclKind::Behavior: return "behavior";
        case DeclKind::Flow: return "flow";
        default: return "system";
    }
}

}  // namespace

Expected<CheckedModule> check(std::span<const SourceInput> sources, Allocator allocator) {
    CheckedModule m(allocator);
    std::size_t name_bytes = 0;
    for (const SourceInput& s : sources) name_bytes += s.name.size();
    if (!m.names.reserve(name_bytes)) return kOutOfMemory;  // file names keep their address
    for (const SourceInput& s : sources) {
        const std::size_t at = m.names.size();
        if (!m.names.append(s.name.data(), s.name.size())) return kOutOfMemory;
        if (s.text.size() > kMaxSourceBytes) return Error{ErrorCode::InputTooLarge, "source larger than 16 MiB"};
        if (!add_file(m, std::string_view(m.names.data() + at, s.name.size()), s)) return kOutOfMemory;
    }
    if (!take_syntax_errors(m)) return kOutOfMemory;
    if (!m.diagnostics.empty()) return m;
    for (CheckedFile* file : m.files) {
        for (std::size_t i = 0; i < file->tree.nodes.size(); ++i)
            if (!file->types.push(0) || !file->symbols.push(Symbol{SymbolKind::None, 0, 0})) return kOutOfMemory;
    }
    checking::Checker checker{m};
    if (!checker.setup_types()) return kOutOfMemory;
    checker.declare_all();
    if (!checker.oom) checker.check_bodies();
    if (!checker.oom) checker.check_flow();
    if (checker.oom) return kOutOfMemory;
    return m;
}

Expected<Text> check_json(const CheckedModule& m) {
    Lines lines(m.allocator);
    if (!lines.build(m)) return kOutOfMemory;
    std::uint32_t main_file = 0;
    for (std::size_t i = 0; i < m.files.size(); ++i)
        if (!m.files[i]->header) {
            main_file = static_cast<std::uint32_t>(i);
            break;
        }
    const std::string_view strings = view(m.strings);
    json::Writer out(m.allocator);
    out.begin_object();
    out.key("file"), out.string(m.files.empty() ? std::string_view() : m.files[main_file]->name);
    out.key("ok"), out.boolean(m.ok());
    out.key("errors"), out.begin_array();
    for (const CheckDiagnostic& d : m.diagnostics) {
        out.begin_object();
        out.key("code"), out.string(d.code);
        out.key("message"), out.string(strings.substr(d.message_start, d.message_length));
        if (d.file != main_file) out.key("file"), out.string(m.files[d.file]->name);
        out.key("span"), lines.span(out, d.file, d.start, d.end, {});
        out.key("declared_at");
        if (d.declared_end > d.declared_start)
            lines.span(out, d.declared_file, d.declared_start, d.declared_end,
                       d.declared_file != d.file ? m.files[d.declared_file]->name : std::string_view());
        else
            out.null();
        out.key("fix");
        if (d.confidence != nullptr) {
            out.begin_object();
            out.key("replace_with"), out.string(strings.substr(d.replace_start, d.replace_length));
            out.key("confidence"), out.string(d.confidence);
            if (d.fix_start != d.start || d.fix_end != d.end)
                out.key("span"), lines.span(out, d.file, d.fix_start, d.fix_end, {});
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

Expected<Text> schema_json(const CheckedModule& m) {
    json::Writer out(m.allocator);
    Text name(m.allocator);
    bool failed = false;
    out.begin_object();
    out.key("scripts"), out.begin_array();
    for (const Routine& routine : m.routines) {
        const Decl& d = m.decls[routine.decl];
        if (d.header) continue;  // a header states its effects itself
        // writing includes reading
        const auto written = [&](const Effect& read) {
            const EffectKind as_write = read.kind == EffectKind::ReadsSelf ? EffectKind::WritesSelf
                                        : read.kind == EffectKind::ReadsAny ? EffectKind::WritesAny : EffectKind::WritesHost;
            for (std::uint32_t i = routine.effects; i != kNoIndex; i = m.effects[i].next)
                if (m.effects[i].kind == as_write && m.effects[i].name == read.name) return true;
            return false;
        };
        out.begin_object();
        out.key("name"), out.string(d.name);
        out.key("kind"), out.string(routine_kind(d.kind));
        out.key("file"), out.string(m.files[d.file]->name);
        const auto list = [&](const char* key, EffectKind self, EffectKind any, EffectKind host) {
            out.key(key), out.begin_array();
            for (std::uint32_t i = routine.effects; i != kNoIndex; i = m.effects[i].next) {
                const Effect& e = m.effects[i];
                const char* prefix = e.kind == self ? "self." : e.kind == any ? "any." : e.kind == host ? "host." : nullptr;
                if (prefix == nullptr || (e.kind == self && self == EffectKind::ReadsSelf && written(e)) ||
                    (e.kind == any && any == EffectKind::ReadsAny && written(e)) ||
                    (e.kind == host && host == EffectKind::ReadsHost && written(e)))
                    continue;
                name.clear();
                TextOut text{name};
                if (e.kind != EffectKind::Emits) text.put(prefix);
                text.put(e.name);
                failed = failed || text.failed;
                out.string(view(name));
            }
            out.end_array();
        };
        list("reads", EffectKind::ReadsSelf, EffectKind::ReadsAny, EffectKind::ReadsHost);
        list("writes", EffectKind::WritesSelf, EffectKind::WritesAny, EffectKind::WritesHost);
        list("emits", EffectKind::Emits, EffectKind::Emits, EffectKind::Emits);
        if (d.kind == DeclKind::Behavior || d.kind == DeclKind::Flow)
            out.key("frame_bytes"), out.number(routine.frame_bytes);
        out.end_object();
    }
    out.end_array();
    out.end_object();
    if (failed) return kOutOfMemory;
    return out.take();
}

}  // namespace stone
