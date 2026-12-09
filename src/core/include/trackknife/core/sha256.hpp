// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace trackknife::core {

// One-shot FIPS 180-4 SHA-256 over a byte string. Self-contained so that
// Qt-free modules can derive stable content identities without pulling in a
// media or crypto dependency.
[[nodiscard]] std::array<std::uint8_t, 32> sha256(std::string_view bytes);

// The digest as 64 lowercase hexadecimal characters.
[[nodiscard]] std::string sha256_hex(std::string_view bytes);

// The same digest over bytes that come in parts -- a file read or received a
// piece at a time.
class Sha256 final {
  public:
    void update(std::string_view bytes);
    // The digest of everything given; the object is spent after it.
    [[nodiscard]] std::array<std::uint8_t, 32> digest();
    [[nodiscard]] std::string hex();

  private:
    std::array<std::uint32_t, 8> state_{0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
                                        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};
    std::array<std::uint8_t, 64> block_{};
    std::size_t held_{0};
    std::uint64_t length_{0};
};

} // namespace trackknife::core
