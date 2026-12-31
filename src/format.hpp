#pragma once

#include "stone/format.hpp"

namespace stone {

// The children [from, to) of a node as canonical text, indented from column 0, without a final newline.
Expected<Text> format_range(const Tree& tree, std::uint32_t node, std::uint32_t from, std::uint32_t to);

}  // namespace stone
