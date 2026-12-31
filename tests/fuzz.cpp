// Deterministic mutation fuzzer. Input i depends only on the seed and i, so `--only i` reproduces it.
#include <chrono>
#include <cstdlib>
#include <cstring>

#include "generator.hpp"
#include "stone/check.hpp"
#include "support.hpp"

namespace {

constexpr std::uint64_t kDefaultSeed = 0x5701E;
constexpr std::uint64_t kCorpusSize = 64;
constexpr double kHangSeconds = 2.0;

struct Random {
    std::uint64_t state;
    std::uint64_t next() {
        state += 0x9E3779B97F4A7C15ull;
        std::uint64_t z = state;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    std::size_t below(std::size_t n) { return n == 0 ? 0 : static_cast<std::size_t>(next() % n); }
};

const char* const kVocabulary[] = {
    "use",  "let",  "struct", "enum",  "state", "fn",   "behavior", "flow", "system", "pub",  "mut",   "if",
    "else", "match", "for",   "in",    "while", "loop", "break",    "continue", "return", "wait", "race", "sync",
    "hold", "checkpoint", "reads", "writes", "emits", "requires", "ensures", "invariant", "true", "self", "until",
    "some", "on",   "every",  "tick",  "forever", "const", "as",    "x",    "Ok",     "(",    ")",     "[",
    "]",    "{",    "}",      ",",     ":",     "::",   ".",        "..",   "->",     "=>",   "=",     "==",
    "<",    ">",    "<=",     "+",     "-",     "*",    "/",        "+=",   "!",      "&&",   "||",    "&",
    "?",    ";",    "@",      "_",     "\"",    "//",   "/*",       "1",    "1.5",    "2s",   "90deg", "\n",
    "\n",   "\n",   " ",      "@card(\"t\")",   "\xC3\xA9", "\\"};
constexpr std::size_t kVocabularySize = sizeof kVocabulary / sizeof kVocabulary[0];

std::vector<std::string> make_corpus() {
    std::vector<std::string> corpus;
    for (const char* name : support::kExamples) corpus.push_back(support::golden(name));
    for (std::uint64_t i = 0; i < kCorpusSize; ++i) corpus.push_back(support::generate_script(i));
    return corpus;
}

// A slice keeps most inputs small, so a million of them stay affordable under sanitizers.
std::string slice(const std::string& text, Random& random) {
    const std::size_t length = 1 + random.below(random.below(10) == 0 ? 2000 : 250);
    if (text.size() <= length) return text;
    std::size_t begin = random.below(text.size() - length);
    while (begin > 0 && text[begin - 1] != '\n') --begin;
    return text.substr(begin, length);
}

std::string make_input(std::uint64_t seed, std::uint64_t index, const std::vector<std::string>& corpus) {
    Random random{seed ^ (index * 0x2545F4914F6CDD1Dull)};
    std::string out;
    switch (random.below(8)) {
        case 0: {  // raw bytes
            const std::size_t n = random.below(120);
            for (std::size_t i = 0; i < n; ++i) out += static_cast<char>(random.next());
            return out;
        }
        case 1: {  // token soup
            const std::size_t n = random.below(80);
            for (std::size_t i = 0; i < n; ++i) {
                out += kVocabulary[random.below(kVocabularySize)];
                if (random.below(2) == 0) out += ' ';
            }
            return out;
        }
        case 2:  // a whole script, left valid
            return corpus[random.below(corpus.size())];
        default: {  // mutate part of a valid script
            out = random.below(2) == 0 ? "behavior b() {\n" + slice(corpus[random.below(corpus.size())], random) + "\n}\n"
                                       : slice(corpus[random.below(corpus.size())], random);
            const std::size_t changes = random.below(4);
            for (std::size_t i = 0; i < changes && !out.empty(); ++i) {
                const std::size_t at = random.below(out.size());
                switch (random.below(5)) {
                    case 0: out.erase(at, 1 + random.below(8)); break;
                    case 1: out.insert(at, kVocabulary[random.below(kVocabularySize)]); break;
                    case 2: out[at] = static_cast<char>(random.next()); break;
                    case 3: out.insert(at, out.substr(random.below(out.size()), random.below(40))); break;
                    default: out.resize(at); break;
                }
            }
            return out;
        }
    }
}

[[noreturn]] void fail(std::uint64_t index, const char* what, const std::string& input) {
    std::printf("fuzz: input %llu: %s\n---\n%s\n---\n", static_cast<unsigned long long>(index), what, input.c_str());
    std::exit(1);
}

// The checker takes any text, as a script or as a header, and answers with diagnostics that are valid JSON.
void check(std::uint64_t index, const std::string& script, const std::string& header) {
    const stone::SourceInput sources[] = {{"h.stonehost", header, true}, {"f.stone", script, false}};
    auto module = stone::check(sources);
    if (!module) fail(index, "check returned an error", script);
    auto report = stone::check_json(*module);
    if (!report || !stone::json::parse(stone::view(*report))) fail(index, "bad check JSON", script);
    if (!module->ok()) return;
    auto schema = stone::schema_json(*module);
    if (!schema || !stone::json::parse(stone::view(*schema))) fail(index, "bad schema JSON", script);
}

// Lines of an example moved, doubled or dropped: often still valid syntax, seldom still valid Stone.
std::string shuffled_example(std::uint64_t index, const std::vector<std::string>& corpus) {
    Random random{index * 0x9E3779B97F4A7C15ull};
    const std::string& source = corpus[random.below(std::size(support::kExamples))];
    std::vector<std::string> lines;
    for (std::size_t at = 0; at < source.size();) {
        const std::size_t end = source.find('\n', at);
        lines.push_back(source.substr(at, end - at + 1));
        at = end == std::string::npos ? source.size() : end + 1;
    }
    for (std::size_t n = 1 + random.below(4); n > 0 && lines.size() > 1; --n) {
        const std::size_t a = random.below(lines.size()), b = random.below(lines.size());
        switch (random.below(3)) {
            case 0: lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(a)); break;
            case 1: lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(a), std::string(lines[b])); break;
            default: std::swap(lines[a], lines[b]); break;
        }
    }
    std::string out;
    for (const std::string& line : lines) out += line;
    return out;
}

void run(std::uint64_t index, const std::string& input, const std::vector<std::string>& corpus, const std::string& header) {
    check(index, "use core, d2, ai, quest\n" + input, header);
    if (index % 16 == 0) check(index, shuffled_example(index, corpus), header);
    if (index % 16 == 1) check(index, input, input);  // as its own header
    auto tree = stone::parse(input);
    if (!tree) fail(index, "parse returned an error", input);
    if (support::leaves_of(*tree) != input) fail(index, "not lossless", input);
    auto report = stone::diagnostics_json(*tree, "f.stone");
    if (!report || !stone::json::parse(stone::view(*report))) fail(index, "bad diagnostics JSON", input);
    if (tree->has_errors()) {
        if (stone::format(*tree)) fail(index, "formatted a broken tree", input);
        auto cards = stone::cards_json(*tree, "f.stone");
        if (cards || cards.error().code != stone::ErrorCode::Syntax) fail(index, "cards of a broken tree", input);
        if (stone::apply_edits(std::move(*tree), "{\"edits\":[]}")) fail(index, "edited a broken tree", input);
        return;
    }
    auto text = stone::format(*tree);
    if (!text) fail(index, "format failed", input);
    const std::string first = support::text_of(*text);
    auto again = stone::parse(first);
    if (!again || again->has_errors()) fail(index, "formatted text does not parse", input);
    if (!stone::same_shape(*tree, *again)) fail(index, "formatting changed the structure", input);
    if (support::comments_of(*tree) != support::comments_of(*again)) fail(index, "comment lost", input);
    if (support::formatted(first) != first) fail(index, "not idempotent", input);
    auto cards = stone::cards_json(*again, "f.stone");
    if (!cards || !stone::json::parse(stone::view(*cards))) fail(index, "bad cards JSON", input);
    Random random{index};
    const std::string request = "{\"edits\":[{\"op\":\"delete\",\"id\":\"r/" + std::to_string(random.below(3)) +
                                (random.below(2) == 0 ? "/0/" + std::to_string(random.below(3)) : std::string()) + "\"}]}";
    if (random.below(4) == 0) {  // a damaged request must be refused or applied, never worse
        std::string damaged = "{\"edits\":[{\"op\":\"insert\",\"list\":\"r/0/0\",\"index\":0,\"source\":\"wait 1s\"},"
                              "{\"op\":\"set\",\"id\":\"r/0\",\"field\":\"title\",\"value\":\"t\"}]}";
        for (std::size_t i = 1 + random.below(6); i > 0; --i)
            damaged[random.below(damaged.size())] = "\"{}[]:,0/r a\\"[random.below(13)];
        auto other = stone::parse(first);
        if (other) (void)stone::apply_edits(std::move(*other), damaged);
    }
    auto edited = stone::apply_edits(std::move(*again), request);
    if (!edited) return;
    auto parsed = stone::parse(stone::view(edited->source));
    if (!parsed || parsed->has_errors()) fail(index, "edited text does not parse", input);
    auto restored = stone::apply_edits(std::move(*parsed), stone::view(edited->inverse));
    if (!restored || stone::view(restored->source) != first) fail(index, "inverse did not restore the bytes", input);
}

}  // namespace

int main(int argc, char** argv) {
    std::uint64_t iterations = 1'000'000, seed = kDefaultSeed;
    long long only = -1;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (std::strcmp(argv[i], "--iterations") == 0) iterations = std::strtoull(argv[i + 1], nullptr, 10);
        else if (std::strcmp(argv[i], "--seed") == 0) seed = std::strtoull(argv[i + 1], nullptr, 10);
        else if (std::strcmp(argv[i], "--only") == 0) only = std::strtoll(argv[i + 1], nullptr, 10);
    }
    const std::vector<std::string> corpus = make_corpus();
    if (corpus[0].empty()) {
        std::puts("fuzz: golden files not found");
        return 1;
    }
    const std::string header = support::read_file(std::string(STONE_SOURCE_DIR) + "/tests/golden/host.stonehost");
    if (header.empty()) {
        std::puts("fuzz: host header not found");
        return 1;
    }
    const std::uint64_t begin = only >= 0 ? static_cast<std::uint64_t>(only) : 0;
    const std::uint64_t end = only >= 0 ? begin + 1 : iterations;
    double slowest = 0;
    std::uint64_t slowest_input = begin;
    for (std::uint64_t i = begin; i < end; ++i) {
        const std::string input = make_input(seed, i, corpus);
        if (only >= 0) std::printf("%s\n", input.c_str());
        const auto start = std::chrono::steady_clock::now();
        run(i, input, corpus, header);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (seconds > slowest) slowest = seconds, slowest_input = i;
        if (seconds > kHangSeconds) fail(i, "took too long", input);
        if ((i + 1) % 100'000 == 0) {
            std::printf("fuzz: %llu inputs\n", static_cast<unsigned long long>(i + 1));
            std::fflush(stdout);
        }
    }
    std::printf("fuzz: %llu inputs ok, slowest %.3f s (input %llu)\n", static_cast<unsigned long long>(end - begin), slowest,
                static_cast<unsigned long long>(slowest_input));
    return 0;
}
