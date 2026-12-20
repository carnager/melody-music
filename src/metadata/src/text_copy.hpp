// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/metadata/flac_writer.hpp"
#include "trackknife/metadata/local_reader.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace trackknife::metadata::text_writer_detail {

// Every writer must both apply the changes and prove what the new file
// contains. The shared sequence owns the prepared path until that proof
// and the final source revision check have succeeded.
struct CopyWriter {
    std::string_view label;
    std::string_view adapter;
    core::Result<void> (&apply)(const MetadataWritePlanSource&, const std::string&,
                                const core::CancellationToken&);
    core::Result<void> (&verify)(const MetadataWritePlanSource&, const std::string&,
                                 const LocalMetadataRead&, const LocalMetadataRead&,
                                 const core::CancellationToken&);
    std::string_view alternate_adapter{};
    bool exact_revision{false};
};

[[nodiscard]] core::Result<void> validate_text_changes(std::string_view label,
                                                       const MetadataWritePlanSource& plan,
                                                       const std::string& prepared);

[[nodiscard]] core::Result<PreparedFlacMetadataWrite>
prepare_copy(const CopyWriter& writer, const MetadataWritePlanSource& plan,
             const std::string& prepared, const core::CancellationToken& cancellation);

[[nodiscard]] core::Result<std::vector<unsigned char>> read_file_bytes(std::string_view kind,
                                                                       const std::string& path,
                                                                       const std::string& source,
                                                                       const std::string& prepared);

} // namespace trackknife::metadata::text_writer_detail
