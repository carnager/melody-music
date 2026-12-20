// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/cancellation.hpp"
#include "trackknife/core/result.hpp"
#include "trackknife/metadata/artwork.hpp"
#include "trackknife/metadata/write_plan.hpp"

#include <flacpicture.h>

#include <string>

// Internal seams shared between the text and artwork writers of one
// container: the preservation proof of a format must be one
// implementation, whichever kind of metadata was rewritten. Defined in the
// respective writer translation units.
namespace trackknife::metadata::preservation_detail {
[[nodiscard]] core::Result<void> rewrite_flac_composed(const MetadataWritePlanSource&,
                                                       const std::string&,
                                                       const core::CancellationToken&);
[[nodiscard]] core::Result<void> verify_flac_binary_preservation(const MetadataWritePlanSource&,
                                                                 const std::string&,
                                                                 const core::CancellationToken&);

// MPEG audio region byte-identical between the leading ID3v2 tag
// and any ID3v1/APEv2 trailers, with every APEv2 binary item preserved.
[[nodiscard]] core::Result<void>
verify_mp3_binary_preservation(const std::string& source_raw_path,
                               const std::string& prepared_raw_path,
                               const core::CancellationToken& cancellation);

// Ftyp, every mdat, and every other non-moov/free top-level box
// byte-identical and in unchanged order.
[[nodiscard]] core::Result<void>
verify_mp4_box_preservation(const std::string& source_raw_path,
                            const std::string& prepared_raw_path,
                            const core::CancellationToken& cancellation);

// Every Ogg packet but the comment byte-identical, the comment
// packet's codec magic kept, the packet count unchanged.
[[nodiscard]] core::Result<void>
verify_ogg_packet_preservation(const std::string& source_raw_path,
                               const std::string& prepared_raw_path, bool opus,
                               const core::CancellationToken& cancellation);

} // namespace trackknife::metadata::preservation_detail

namespace trackknife::metadata::artwork_detail {

// The shared FLAC/ID3v2 picture-type vocabulary for added pictures;
// APIC types share FLAC's numbering.
[[nodiscard]] TagLib::FLAC::Picture::Type canonical_picture_type(ArtworkRole role);

} // namespace trackknife::metadata::artwork_detail
