// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/cancellation.hpp"
#include "trackknife/metadata/artwork_write_plan.hpp"
#include "trackknife/metadata/flac_writer.hpp"

#include <string>

namespace trackknife::metadata {

struct PreparedArtworkWrite {
    std::string source_raw_path;
    std::string prepared_raw_path;
    core::LocalSourceRevision source_revision;
    core::LocalSourceRevision prepared_revision;
    MetadataDocument document;
    LocalArtworkInventory inventory;
    friend bool operator==(const PreparedArtworkWrite&, const PreparedArtworkWrite&) = default;
};

// Synchronous prepared copies for bounded mutation workers. Both entry points
// recheck the review, verify the resulting inventory and prove preservation
// before handing the distinct file to the journaled committer.
[[nodiscard]] core::Result<PreparedFlacMetadataWrite>
prepare_composed_metadata_write_copy(const MetadataWritePlanSource&, const std::string&,
                                     const core::CancellationToken& = {});

// Dispatches one ready artwork write-plan source to its qualified writer
// by adapter name, mirroring prepare_qualified_metadata_write_copy.
[[nodiscard]] core::Result<PreparedArtworkWrite>
prepare_qualified_artwork_write_copy(const ArtworkWritePlanSource& source_plan,
                                     const std::string& prepared_raw_path,
                                     const core::CancellationToken& cancellation = {});

} // namespace trackknife::metadata
