#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace espmgr
{

using Sha256Digest = std::array<uint8_t, 32>;

// SHA-256 (FIPS 180-4) of `data`. For the Signed Statement of a Manifest, which is small; the
// firmware image itself is hashed by the UpdateDriver while it's written.
Sha256Digest sha256(std::string_view data);

// A digest as 64 lower-case hex digits.
std::string toHex(const Sha256Digest& digest);

}  // namespace espmgr
