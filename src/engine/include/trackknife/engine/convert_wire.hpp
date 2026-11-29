// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/convert/preset.hpp"
#include "trackknife/core/result.hpp"
#include "trackknife/protocol/message.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace trackknife::engine {

// ADR-0362: an encoder preset as Melody holds it -- a built-in or one the
// person saved, with its rate and depth -- sent along with a convert.apply
// the engine makes it with, as a naming layout is (ADR-0339). Decoding
// checks what saving it checks; whether the engine's FFmpeg can make it is
// asked apart.
[[nodiscard]] protocol::Json encode_encoder_preset(const convert::EncoderPreset& preset);
[[nodiscard]] core::Result<convert::EncoderPreset>
decode_encoder_preset(const protocol::Json& value);

// What a convert.apply made: each file it was asked for, where its
// conversion went, and whether it was made or why not.
struct ConvertedFile {
    std::string source_raw_path;
    std::string target_raw_path;
    bool converted{false};
    std::optional<std::string> error;

    friend bool operator==(const ConvertedFile&, const ConvertedFile&) = default;
};

struct ConvertedFiles {
    std::vector<ConvertedFile> files;
    // Already there, and passed over (a conversion into a folder).
    std::size_t passed{0U};
    std::vector<std::string> problems;

    friend bool operator==(const ConvertedFiles&, const ConvertedFiles&) = default;
};

[[nodiscard]] core::Result<ConvertedFiles> decode_converted_files(const protocol::Json& value);

} // namespace trackknife::engine
