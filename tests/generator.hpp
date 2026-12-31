// Random but valid Stone scripts, with random layout and comments. Same seed, same script.
#pragma once

#include <cstdint>
#include <string>

namespace support {

std::string generate_script(std::uint64_t seed);

}  // namespace support
