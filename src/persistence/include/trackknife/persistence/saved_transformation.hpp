// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/stable_id.hpp"
#include "trackknife/metadata/transformation.hpp"

namespace trackknife::persistence {

struct SavedMetadataTransformationChain {
    core::StableId id;
    metadata::MetadataTransformationChain chain;
    bool automatic{false};

    friend bool operator==(const SavedMetadataTransformationChain&,
                           const SavedMetadataTransformationChain&) = default;
};

} // namespace trackknife::persistence
