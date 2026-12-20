// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/metadata/wavpack_writer.hpp"

#include "apev2_trailer_detail.hpp"
#include "text_copy.hpp"
#include "text_writer_detail.hpp"

#include <wavpackfile.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace trackknife::metadata {
namespace {

using text_writer_detail::writer_error;

constexpr std::string_view wavpack_label = "WavPack";
constexpr std::string_view wavpack_adapter = "taglib-wavpack-v1";

// The qualification proof: audio bytes identical, every binary/external
// APEv2 item carried over byte-exactly, and none invented. ID3v1 trailers
// are rejected rather than half-preserved.
[[nodiscard]] core::Result<void>
verify_wavpack_binary_preservation(const std::string& source_raw_path,
                                   const std::string& prepared_raw_path,
                                   const core::CancellationToken& cancellation) {
    auto source_bytes = text_writer_detail::read_file_bytes("a WavPack", source_raw_path,
                                                            source_raw_path, prepared_raw_path);
    if (!source_bytes) {
        return std::unexpected(std::move(source_bytes.error()));
    }
    if (cancellation.is_cancellation_requested()) {
        return std::unexpected(
            text_writer_detail::cancelled(wavpack_label, source_raw_path, prepared_raw_path));
    }
    auto prepared_bytes = text_writer_detail::read_file_bytes("a WavPack", prepared_raw_path,
                                                              source_raw_path, prepared_raw_path);
    if (!prepared_bytes) {
        return std::unexpected(std::move(prepared_bytes.error()));
    }
    const auto wvpk_marker = [](const std::vector<unsigned char>& bytes) {
        return bytes.size() >= 4U && bytes[0] == 'w' && bytes[1] == 'v' && bytes[2] == 'p' &&
               bytes[3] == 'k';
    };
    if (!wvpk_marker(*source_bytes) || !wvpk_marker(*prepared_bytes)) {
        return std::unexpected(writer_error(core::ErrorCode::backend,
                                            "the file does not start with a WavPack block",
                                            source_raw_path, prepared_raw_path));
    }
    const auto malformed = [&] {
        return writer_error(core::ErrorCode::backend, "the WavPack APEv2 trailer is malformed",
                            source_raw_path, prepared_raw_path);
    };
    auto source_layout = apev2_trailer_detail::parse_trailer_layout(*source_bytes, malformed());
    if (!source_layout) {
        return std::unexpected(std::move(source_layout.error()));
    }
    auto prepared_layout = apev2_trailer_detail::parse_trailer_layout(*prepared_bytes, malformed());
    if (!prepared_layout) {
        return std::unexpected(std::move(prepared_layout.error()));
    }
    if (source_layout->id3v1_present || prepared_layout->id3v1_present) {
        return std::unexpected(
            writer_error(core::ErrorCode::unsupported,
                         "WavPack sources carrying an ID3v1 trailer are not qualified",
                         source_raw_path, prepared_raw_path));
    }
    if (source_layout->audio_end != prepared_layout->audio_end ||
        !std::equal(source_bytes->begin(),
                    source_bytes->begin() + static_cast<std::ptrdiff_t>(source_layout->audio_end),
                    prepared_bytes->begin())) {
        return std::unexpected(writer_error(core::ErrorCode::conflict,
                                            "prepared WavPack audio blocks differ from the source",
                                            source_raw_path, prepared_raw_path));
    }
    if (!apev2_trailer_detail::preserved_items_match(*source_layout, *prepared_layout)) {
        return std::unexpected(
            writer_error(core::ErrorCode::conflict,
                         "a prepared WavPack APEv2 binary item differs from the source",
                         source_raw_path, prepared_raw_path));
    }
    return {};
}

[[nodiscard]] core::Result<void> apply_text_changes(const MetadataWritePlanSource& source_plan,
                                                    const std::string& prepared_raw_path,
                                                    const core::CancellationToken& cancellation) {
    TagLib::WavPack::File file{prepared_raw_path.c_str(), false};
    if (!file.isValid()) {
        return std::unexpected(writer_error(core::ErrorCode::backend,
                                            "TagLib rejected the prepared WavPack copy",
                                            source_plan.raw_path, prepared_raw_path));
    }
    return text_writer_detail::apply_text_changes_to_properties(wavpack_label, source_plan, file,
                                                                prepared_raw_path, cancellation);
}

core::Result<void> verify_copy(const MetadataWritePlanSource& source_plan,
                               const std::string& prepared_raw_path,
                               const LocalMetadataRead& before, const LocalMetadataRead& after,
                               const core::CancellationToken& cancellation) {
    auto text = text_writer_detail::verify_text_result(
        wavpack_label, before.document, after.document, source_plan, prepared_raw_path);
    if (!text) {
        return text;
    }
    return verify_wavpack_binary_preservation(source_plan.raw_path, prepared_raw_path,
                                              cancellation);
}

} // namespace

core::Result<PreparedWavPackMetadataWrite>
prepare_wavpack_metadata_write_copy(const MetadataWritePlanSource& source_plan,
                                    const std::string& prepared_raw_path,
                                    const core::CancellationToken& cancellation) {
    return text_writer_detail::prepare_copy({.label = wavpack_label,
                                             .adapter = wavpack_adapter,
                                             .apply = apply_text_changes,
                                             .verify = verify_copy,
                                             .exact_revision = true},
                                            source_plan, prepared_raw_path, cancellation);
}

} // namespace trackknife::metadata
