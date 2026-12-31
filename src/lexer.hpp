#pragma once

#include "stone/syntax.hpp"

namespace stone {

// Appends the tokens of tree.text[begin, end) to tree.tokens, trivia included, then one EndOfFile.
// Returns false when out of memory. Every byte belongs to exactly one token.
[[nodiscard]] bool lex(Tree& tree, std::uint32_t begin, std::uint32_t end);

}  // namespace stone
