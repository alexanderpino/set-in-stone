// Card data out, tree edits in. Design: D6.
#pragma once

#include "stone/syntax.hpp"

namespace stone {

struct EditResult {
    Text source;   // formatted text after the edits
    Text inverse;  // {"edits":[...]} that restores the input
};

Expected<Text> cards_json(const Tree& tree, std::string_view file_name);

// tree is consumed: edits graft into its arena.
Expected<EditResult> apply_edits(Tree tree, std::string_view edits_json);

}  // namespace stone
