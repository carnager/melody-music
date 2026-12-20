// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "trackknife/core/cancellation.hpp"
#include "trackknife/core/result.hpp"

#include <cstdint>
#include <string>

namespace trackknife::engine {

// A file's best audio stream, as the tagger's technical panel shows it.
struct FileTechnicals {
    std::string codec;
    int sample_rate{0};
    int bits{0};
    int channels{0};
    std::int64_t bit_rate{0};
    std::int64_t duration_ms{-1};

    friend bool operator==(const FileTechnicals&, const FileTechnicals&) = default;
};

// This process's reading of it: formats::probe_local_media.
[[nodiscard]] core::Result<FileTechnicals>
probe_local_technicals(const std::string& raw_path, const core::CancellationToken& cancellation);

} // namespace trackknife::engine
