// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/result.hpp"
#include "trackknife/metadata/write_plan.hpp"

#include <mp4file.h>
#include <mpegfile.h>

#include <string>

namespace trackknife::metadata {

struct LocalMetadataRead;

// The steps a format's writer takes after the generic property write, on a
// file already open -- a prepared copy, or the overlay of an in-place write
// -- so both paths write exactly the same.
namespace mp3_detail {
// The FMPS rating's TXXX spelled as specified, and Windows Media
// Player's POPM carrying the same rating.
[[nodiscard]] core::Result<void> apply_rating_frames_to(const MetadataWritePlanSource& source_plan,
                                                        TagLib::MPEG::File& file,
                                                        const std::string& prepared_raw_path);
// In-place verification reads the overlay at the source path.
[[nodiscard]] core::Result<void> verify_tags(const MetadataWritePlanSource& plan,
                                             const LocalMetadataRead& before,
                                             const LocalMetadataRead& after,
                                             const std::string& prepared = {});
} // namespace mp3_detail

namespace mp4_detail {
// The FMPS rating atom spelled as specified.
[[nodiscard]] core::Result<void> spell_rating_atom_in(const MetadataWritePlanSource& source_plan,
                                                      TagLib::MP4::File& file,
                                                      const std::string& prepared_raw_path);
} // namespace mp4_detail

} // namespace trackknife::metadata
