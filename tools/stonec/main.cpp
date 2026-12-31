// stonec: check, fmt and cards. Exit codes: 0 ok, 1 the source or edit is wrong, 2 usage or I/O.
#include <cstdio>
#include <filesystem>
#include <system_error>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "stone/cards.hpp"
#include "stone/check.hpp"
#include "stone/format.hpp"
#include "stone/json.hpp"

namespace {

constexpr int kOk = 0;
constexpr int kRejected = 1;
constexpr int kUsage = 2;

constexpr const char* kHelp =
    "usage: stonec check [--format=agent] [--schema] [--host HEADER]... [FILE...]\n"
    "       stonec fmt [--write | --check] FILE\n"
    "       stonec cards FILE [--edit EDITS.json [--write]]\n";

bool read_file(const char* path, stone::Text& out) {
    std::FILE* file = std::fopen(path, "rb");
    if (file == nullptr) return false;
    char buffer[65536];
    bool ok = true;
    std::size_t got = 0;
    // one byte more than the limit is enough for the library to refuse it
    while (ok && out.size() <= stone::kMaxSourceBytes && (got = std::fread(buffer, 1, sizeof buffer, file)) > 0)
        ok = out.append(buffer, got);
    ok = ok && std::ferror(file) == 0;
    std::fclose(file);
    return ok;
}

void print(std::string_view text) { std::fwrite(text.data(), 1, text.size(), stdout); }

// Writes beside the file and renames over it, so a failure leaves the original.
bool replace_file(const char* path, std::string_view content) {
    std::error_code ignored;
    std::filesystem::path temporary(path);
    temporary += ".stonec-tmp";
#ifdef _WIN32
    std::FILE* file = _wfopen(temporary.c_str(), L"wb");
#else
    std::FILE* file = std::fopen(temporary.c_str(), "wb");
#endif
    if (file == nullptr) return false;
    bool ok = std::fwrite(content.data(), 1, content.size(), file) == content.size();
    ok = std::fclose(file) == 0 && ok;
    std::error_code error;
    if (ok) std::filesystem::rename(temporary, path, error);
    if (!ok || error) std::filesystem::remove(temporary, ignored);
    return ok && !error;
}

int io_error(const char* what, const char* path) {
    std::fprintf(stderr, "stonec: %s: %s\n", what, path);
    return kUsage;
}

int library_error(const stone::Error& error, const char* path) {
    std::fprintf(stderr, "stonec: %s: %s\n", path, error.message);
    return error.code == stone::ErrorCode::Syntax || error.code == stone::ErrorCode::BadEdit ||
                   error.code == stone::ErrorCode::BadJson
               ? kRejected
               : kUsage;
}

// One `file:line:col: code: message` line per error, read back from the agent JSON.
void print_human(std::FILE* stream, const stone::Tree& tree, const char* path) {
    auto json = stone::diagnostics_json(tree, path);
    if (!json) return;
    auto document = stone::json::parse(stone::view(*json));
    if (!document) return;
    for (auto error = document->root().get("errors").first(); error; error = error.next()) {
        const auto span = error.get("span");
        const auto code = error.get("code").str();
        const auto message = error.get("message").str();
        std::fprintf(stream, "%s:%d:%d: %.*s: %.*s\n", path, static_cast<int>(span.get("line").number()),
                     static_cast<int>(span.get("col").number()), static_cast<int>(code.size()), code.data(),
                     static_cast<int>(message.size()), message.data());
    }
}

// Reads and parses; on success `status` stays kOk.
stone::Expected<stone::Tree> load(const char* path, int& status) {
    stone::Text source;
    if (!read_file(path, source)) {
        status = io_error("cannot read", path);
        return stone::Error{stone::ErrorCode::BadEdit, "unreadable"};
    }
    auto tree = stone::parse(stone::view(source));
    if (!tree) status = library_error(tree.error(), path);
    return tree;
}

// One `file:line:col: code: message` line per error, read back from the checker's JSON.
bool print_report(std::string_view report) {
    auto document = stone::json::parse(report);
    if (!document) return false;
    const auto main_file = document->root().get("file").str();
    for (auto error = document->root().get("errors").first(); error; error = error.next()) {
        const auto span = error.get("span");
        const auto file = error.get("file") ? error.get("file").str() : main_file;
        const auto code = error.get("code").str();
        const auto message = error.get("message").str();
        std::printf("%.*s:%d:%d: %.*s: %.*s\n", static_cast<int>(file.size()), file.data(),
                    static_cast<int>(span.get("line").number()), static_cast<int>(span.get("col").number()),
                    static_cast<int>(code.size()), code.data(), static_cast<int>(message.size()), message.data());
    }
    return true;
}

int check(int count, char** args) {
    bool agent = false, schema = false;
    stone::Vec<const char*> paths;
    stone::Vec<bool> headers;
    for (int i = 0; i < count; ++i) {
        const std::string_view arg = args[i];
        const bool host = arg == "--host";
        if (arg == "--format=agent") agent = true;
        else if (arg == "--format=human") agent = false;
        else if (arg == "--schema") schema = true;
        else if (host && i + 1 == count) return io_error("--host needs a file", args[i]);
        else if (!host && arg.starts_with("--")) return io_error("unknown option", args[i]);
        else if (!paths.push(host ? args[++i] : args[i]) || !headers.push(host)) return io_error("out of memory", args[i]);
    }
    if (paths.empty()) {
        std::fputs(kHelp, stderr);
        return kUsage;
    }
    // every file is read before any view into the texts is taken
    stone::Vec<char> bytes;
    stone::Vec<std::size_t> ends;
    for (const char* path : paths) {
        stone::Text source;
        if (!read_file(path, source)) return io_error("cannot read", path);
        if (!bytes.append(source.data(), source.size()) || !ends.push(bytes.size())) return io_error("out of memory", path);
    }
    stone::Vec<stone::SourceInput> inputs;
    for (std::size_t i = 0; i < paths.size(); ++i) {
        const std::size_t begin = i == 0 ? 0 : ends[i - 1];
        if (!inputs.push({paths[i], std::string_view(bytes.data() + begin, ends[i] - begin), headers[i]}))
            return io_error("out of memory", paths[i]);
    }
    auto module = stone::check(std::span<const stone::SourceInput>(inputs.data(), inputs.size()));
    if (!module) return library_error(module.error(), paths[0]);
    auto report = schema && module->ok() ? stone::schema_json(*module) : stone::check_json(*module);
    if (!report) return library_error(report.error(), paths[0]);
    if (agent || (schema && module->ok())) {
        print(stone::view(*report));
        print("\n");
    } else if (!print_report(stone::view(*report))) {
        return io_error("cannot render the report of", paths[0]);
    }
    return module->ok() ? kOk : kRejected;
}

int fmt(int count, char** args) {
    bool write = false, only_check = false;
    const char* path = nullptr;
    for (int i = 0; i < count; ++i) {
        const std::string_view arg = args[i];
        if (arg == "--write") write = true;
        else if (arg == "--check") only_check = true;
        else if (!arg.starts_with("--") && path == nullptr) path = args[i];
        else return io_error("unexpected argument", args[i]);
    }
    if (path == nullptr || (write && only_check)) {
        std::fputs(kHelp, stderr);
        return kUsage;
    }
    int status = kOk;
    auto tree = load(path, status);
    if (!tree) return status;
    if (tree->has_errors()) {
        print_human(stderr, *tree, path);
        return kRejected;
    }
    auto text = stone::format(*tree);
    if (!text) return library_error(text.error(), path);
    const bool same = stone::view(*text) == tree->source();
    if (only_check) return same ? kOk : kRejected;
    if (!write) print(stone::view(*text));
    else if (!same && !replace_file(path, stone::view(*text))) return io_error("cannot write", path);
    return kOk;
}

int refuse(const char* message) {
    stone::json::Writer reply;
    reply.begin_object();
    reply.key("ok"), reply.boolean(false);
    reply.key("error"), reply.string(message);
    reply.end_object();
    if (auto text = reply.take()) print(stone::view(*text)), print("\n");
    return kRejected;
}

int cards(int count, char** args) {
    bool write = false;
    const char* path = nullptr;
    const char* edits_path = nullptr;
    for (int i = 0; i < count; ++i) {
        const std::string_view arg = args[i];
        if (arg == "--write") write = true;
        else if (arg == "--edit" && i + 1 < count) edits_path = args[++i];
        else if (!arg.starts_with("--") && path == nullptr) path = args[i];
        else return io_error("unexpected argument", args[i]);
    }
    if (path == nullptr || (write && edits_path == nullptr)) {
        std::fputs(kHelp, stderr);
        return kUsage;
    }
    int status = kOk;
    auto tree = load(path, status);
    if (!tree) return status;
    if (tree->has_errors()) {
        print_human(stderr, *tree, path);
        return kRejected;
    }
    if (edits_path == nullptr) {
        auto json = stone::cards_json(*tree, path);
        if (!json) return library_error(json.error(), path);
        print(stone::view(*json));
        print("\n");
        return kOk;
    }
    stone::Text edits;
    if (!read_file(edits_path, edits)) return io_error("cannot read", edits_path);
    auto result = stone::apply_edits(std::move(*tree), stone::view(edits));
    if (!result) {
        if (result.error().code == stone::ErrorCode::OutOfMemory) return library_error(result.error(), path);
        return refuse(result.error().message);
    }
    if (write && !replace_file(path, stone::view(result->source))) return io_error("cannot write", path);
    stone::json::Writer reply;
    reply.begin_object();
    reply.key("ok"), reply.boolean(true);
    reply.key("source"), reply.string(stone::view(result->source));
    reply.key("inverse"), reply.raw(stone::view(result->inverse));
    reply.end_object();
    auto text = reply.take();
    if (!text) return library_error(text.error(), path);
    print(stone::view(*text));
    print("\n");
    return kOk;
}

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);  // formatted source must keep LF
#endif
    if (argc >= 2) {
        const std::string_view command = argv[1];
        if (command == "check") return check(argc - 2, argv + 2);
        if (command == "fmt") return fmt(argc - 2, argv + 2);
        if (command == "cards") return cards(argc - 2, argv + 2);
    }
    std::fputs(kHelp, stderr);
    return kUsage;
}
