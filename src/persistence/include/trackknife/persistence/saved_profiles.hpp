// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/stable_id.hpp"
#include "trackknife/operations/output_path_plan.hpp"

namespace trackknife::persistence {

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

} // namespace trackknife::persistence
