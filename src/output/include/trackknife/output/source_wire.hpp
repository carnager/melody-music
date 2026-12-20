// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "trackknife/formats/decoder.hpp"
#include "trackknife/protocol/message.hpp"

namespace trackknife::output {

// Queue replies, saved playlists, scans and output agents describe the
// same audio. Compact edits leave absent numbers out of the object.
enum class MissingFields { null, omit };

[[nodiscard]] protocol::Json selection_json(const formats::AudioSourceSelection& selection,
                                            MissingFields missing = MissingFields::null);
[[nodiscard]] protocol::Json segment_json(const formats::SampleRange& range,
                                          MissingFields missing = MissingFields::null);
[[nodiscard]] protocol::Json gain_json(const formats::ReplayGainInfo& gain,
                                       MissingFields missing = MissingFields::null);

[[nodiscard]] core::Result<formats::AudioSourceSelection>
selection_from_json(const protocol::Json& value);
[[nodiscard]] core::Result<formats::SampleRange> segment_from_json(const protocol::Json& value);
struct AudioFields {
    std::optional<formats::AudioSourceSelection> selection;
    std::optional<formats::SampleRange> segment;
    std::optional<formats::ReplayGainInfo> replay_gain;
};

[[nodiscard]] core::Result<AudioFields> audio_fields(const protocol::Json& value);

} // namespace trackknife::output
