// Parser entry points beyond parse(): fragments for tree edits.
#pragma once

#include "stone/syntax.hpp"

namespace stone {

enum class Fragment : std::uint8_t { Items, Statements, MatchArms, RaceArms, Expression, Pattern, Type, Annotation };

// Appends `text` to tree.text, parses it into the same arena and returns a node holding the result:
// for Items, Statements and Arms the elements and trivia; for the others that one node and its trivia. Syntax errors are appended to tree.diagnostics.
Expected<std::uint32_t> parse_fragment(Tree& tree, std::string_view text, Fragment fragment);

}  // namespace stone
