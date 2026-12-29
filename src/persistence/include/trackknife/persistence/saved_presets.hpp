// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/stable_id.hpp"

#include <cstdint>
#include <string>

namespace trackknife::persistence {

struct TrackViewPreset {
    std::string binding;
    std::string header_state;

    friend bool operator==(const TrackViewPreset&, const TrackViewPreset&) = default;
};

struct SavedMetadataTransformationChain;
struct SavedOutputLayoutProfile;
struct SavedDestinationProfile;
struct SavedEncoderPreset;

// Versioned query definitions; result lists remain independent snapshots.
enum class SavedSearchScope : std::uint8_t { library, current_tab, server };
struct SavedSearch {
    core::StableId id;
    std::string name;
    std::string expression;
    std::string dialect{"tkq-1"};
    SavedSearchScope scope{SavedSearchScope::library};
    // The list view its results open in, by id; empty, as new lists do.
    std::string list_view{};
    std::uint64_t revision{0U}; // zero creates; loaded revisions gate updates/deletion
    friend bool operator==(const SavedSearch&, const SavedSearch&) = default;
};

} // namespace trackknife::persistence
