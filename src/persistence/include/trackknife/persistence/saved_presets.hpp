// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/convert/preset.hpp"
#include "trackknife/core/stable_id.hpp"
#include "trackknife/metadata/transformation.hpp"
#include "trackknife/operations/output_path_plan.hpp"

#include <cstdint>
#include <string>

namespace trackknife::persistence {

struct TrackViewPreset {
    std::string binding;
    std::string header_state;

    friend bool operator==(const TrackViewPreset&, const TrackViewPreset&) = default;
};

struct SavedMetadataTransformationChain {
    core::StableId id;
    metadata::MetadataTransformationChain chain;
    bool automatic{false};

    friend bool operator==(const SavedMetadataTransformationChain&,
                           const SavedMetadataTransformationChain&) = default;
};

struct SavedOutputLayoutProfile {
    core::StableId id;
    operations::OutputLayoutProfile profile;

    friend bool operator==(const SavedOutputLayoutProfile&,
                           const SavedOutputLayoutProfile&) = default;
};

struct SavedDestinationProfile {
    core::StableId id;
    operations::DestinationProfile profile;

    friend bool operator==(const SavedDestinationProfile&,
                           const SavedDestinationProfile&) = default;
};

// A user-defined encode target beside the built-in presets. Editing any
// preset saves a new profile; built-ins are immutable.
struct SavedEncoderPreset {
    core::StableId id;
    convert::EncoderPreset preset;

    friend bool operator==(const SavedEncoderPreset&, const SavedEncoderPreset&) = default;
};

// Versioned query definitions; result lists remain independent snapshots.
enum class SavedSearchScope : std::uint8_t { library, current_tab, server };
struct SavedSearch {
    core::StableId id;
    std::string name;
    std::string expression;
    std::string dialect{"tkq-1"};
    SavedSearchScope scope{SavedSearchScope::library};
    std::uint64_t revision{0U}; // zero creates; loaded revisions gate updates/deletion
    friend bool operator==(const SavedSearch&, const SavedSearch&) = default;
};

} // namespace trackknife::persistence
