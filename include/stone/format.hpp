// Canonical text. The only writer of Stone source. Design: D5.
#pragma once

#include "stone/syntax.hpp"

namespace stone {

// Fails with ErrorCode::Syntax when the tree has diagnostics.
Expected<Text> format(const Tree& tree);

}  // namespace stone
