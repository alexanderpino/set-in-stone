"""Part A of the spec must stay below 1500 cl100k_base tokens (ROADMAP, proposal 1)."""
import sys

import tiktoken

LIMIT = 1500

text = open(sys.argv[1], encoding="utf-8").read()
part_a = text[text.index("# Part A"):text.index("# Part B")]
count = len(tiktoken.get_encoding("cl100k_base").encode(part_a))
print(f"Part A: {count} cl100k_base tokens (limit {LIMIT}, tiktoken {tiktoken.__version__})")
sys.exit(0 if count < LIMIT else 1)
