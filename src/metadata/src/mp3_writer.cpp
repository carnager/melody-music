// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/metadata/mp3_writer.hpp"
#include "trackknife/metadata/artwork_writers.hpp"

#include "apev2_trailer_detail.hpp"
#include "container_preservation_detail.hpp"
#include "text_copy.hpp"
#include "text_writer_detail.hpp"
#include "trackknife/metadata/mp4_writer.hpp"
#include "trackknife/metadata/ogg_writer.hpp"
#include "trackknife/metadata/ratings.hpp"
#include "trackknife/metadata/wavpack_writer.hpp"
#include "writer_steps_detail.hpp"

#include <id3v2tag.h>
#include <mpegfile.h>
#include <popularimeterframe.h>
#include <textidentificationframe.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace trackknife::metadata {
namespace {

using text_writer_detail::writer_error;

constexpr std::string_view mp3_label = "MP3";
constexpr std::string_view mp3_adapter = "taglib-mpeg-v1";
constexpr std::size_t id3v2_header_size = 10U;

// The MPEG audio region starts after the optional leading ID3v2 tag, whose
// length is carried in its own syncsafe-size header (plus a footer when the
// footer flag is set).
[[nodiscard]] core::Result<std::size_t> audio_begin(const std::vector<unsigned char>& bytes,
                                                    const std::string& source_raw_path,
                                                    const std::string& prepared_raw_path) {
    if (bytes.size() < 2U) {
        return std::unexpected(writer_error(core::ErrorCode::backend,
                                            "the file is too small to be an MP3", source_raw_path,
                                            prepared_raw_path));
    }
    if (!(bytes.size() >= 3U && bytes[0] == 'I' && bytes[1] == 'D' && bytes[2] == '3')) {
        return std::size_t{0U};
    }
    if (bytes.size() < id3v2_header_size) {
        return std::unexpected(writer_error(core::ErrorCode::backend,
                                            "the leading ID3v2 header is truncated",
                                            source_raw_path, prepared_raw_path));
    }
    const auto flags = bytes[5];
    std::size_t size = 0U;
    for (std::size_t index = 6U; index < 10U; ++index) {
        if ((bytes[index] & 0x80U) != 0U) {
            return std::unexpected(writer_error(core::ErrorCode::backend,
                                                "the leading ID3v2 size is not syncsafe",
                                                source_raw_path, prepared_raw_path));
        }
        size = (size << 7U) | (bytes[index] & 0x7FU);
    }
    auto total = id3v2_header_size + size;
    if ((flags & 0x10U) != 0U) {
        total += id3v2_header_size;
    }
    if (total > bytes.size()) {
        return std::unexpected(writer_error(core::ErrorCode::backend,
                                            "the leading ID3v2 tag exceeds the file",
                                            source_raw_path, prepared_raw_path));
    }
    return total;
}

} // namespace

// The qualification proof, shared with the APIC artwork writer:
// the MPEG audio region — between the leading ID3v2 tag and
// any trailing ID3v1/APEv2 tags — is byte-identical, and every trailing
// APEv2 binary item survives byte-exactly.
core::Result<void>
preservation_detail::verify_mp3_binary_preservation(const std::string& source_raw_path,
                                                    const std::string& prepared_raw_path,
                                                    const core::CancellationToken& cancellation) {
    auto source_bytes = text_writer_detail::read_file_bytes("an MP3", source_raw_path,
                                                            source_raw_path, prepared_raw_path);
    if (!source_bytes) {
        return std::unexpected(std::move(source_bytes.error()));
    }
    if (cancellation.is_cancellation_requested()) {
        return std::unexpected(
            text_writer_detail::cancelled(mp3_label, source_raw_path, prepared_raw_path));
    }
    auto prepared_bytes = text_writer_detail::read_file_bytes("an MP3", prepared_raw_path,
                                                              source_raw_path, prepared_raw_path);
    if (!prepared_bytes) {
        return std::unexpected(std::move(prepared_bytes.error()));
    }
    auto source_begin = audio_begin(*source_bytes, source_raw_path, prepared_raw_path);
    if (!source_begin) {
        return std::unexpected(std::move(source_begin.error()));
    }
    auto prepared_begin = audio_begin(*prepared_bytes, source_raw_path, prepared_raw_path);
    if (!prepared_begin) {
        return std::unexpected(std::move(prepared_begin.error()));
    }
    const auto malformed = [&] {
        return writer_error(core::ErrorCode::backend, "the MP3 APEv2 trailer is malformed",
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
    if (source_layout->audio_end < *source_begin || prepared_layout->audio_end < *prepared_begin) {
        return std::unexpected(writer_error(core::ErrorCode::backend,
                                            "the MP3 tag regions overlap the audio",
                                            source_raw_path, prepared_raw_path));
    }
    const auto source_audio = source_layout->audio_end - *source_begin;
    const auto prepared_audio = prepared_layout->audio_end - *prepared_begin;
    if (source_audio != prepared_audio ||
        !std::equal(source_bytes->begin() + static_cast<std::ptrdiff_t>(*source_begin),
                    source_bytes->begin() + static_cast<std::ptrdiff_t>(source_layout->audio_end),
                    prepared_bytes->begin() + static_cast<std::ptrdiff_t>(*prepared_begin))) {
        return std::unexpected(writer_error(core::ErrorCode::conflict,
                                            "prepared MP3 audio frames differ from the source",
                                            source_raw_path, prepared_raw_path));
    }
    if (!apev2_trailer_detail::preserved_items_match(*source_layout, *prepared_layout)) {
        return std::unexpected(writer_error(
            core::ErrorCode::conflict, "a prepared MP3 APEv2 binary item differs from the source",
            source_raw_path, prepared_raw_path));
    }
    return {};
}

namespace {

// The rating, where MP3 players look for it. The generic
// mapping wrote FMPS_RATING as a TXXX frame named in capitals; it is named
// as the specification spells it, and Windows Media Player's POPM -- what
// Windows, foobar2000, MusicBee and MediaMonkey read -- carries the same
// rating. Without a rating change, nothing here is touched.
[[nodiscard]] std::optional<std::optional<unsigned>>
planned_rating(const MetadataWritePlanSource& source_plan) {
    const auto canonical = canonicalize_field_name(fmps_rating_field);
    for (const auto& change : source_plan.changes) {
        if (change.canonical_name != canonical) {
            continue;
        }
        const auto& intent = change.intents.front();
        if (intent.kind == StagedMetadataPatchKind::replace_values && !intent.values.empty()) {
            return std::optional{rating_from_fmps(intent.values.front())};
        }
        return std::optional<unsigned>{};
    }
    return std::nullopt;
}

} // namespace

namespace mp3_detail {

core::Result<void> apply_rating_frames_to(const MetadataWritePlanSource& source_plan,
                                          TagLib::MPEG::File& file,
                                          const std::string& prepared_raw_path) {
    const auto planned = planned_rating(source_plan);
    if (!planned) {
        return {};
    }
    auto* tag = file.ID3v2Tag(true);
    const TagLib::String spelling{std::string{fmps_rating_spelling}};
    for (auto* frame : tag->frameList("TXXX")) {
        auto* user = dynamic_cast<TagLib::ID3v2::UserTextIdentificationFrame*>(frame);
        if (user != nullptr && user->description().upper() == spelling.upper()) {
            user->setDescription(spelling);
        }
    }
    const TagLib::String owner{std::string{popularimeter_owner}};
    TagLib::ID3v2::PopularimeterFrame* ours = nullptr;
    for (auto* frame : tag->frameList("POPM")) {
        auto* popm = dynamic_cast<TagLib::ID3v2::PopularimeterFrame*>(frame);
        if (popm != nullptr && popm->email() == owner) {
            ours = popm;
            break;
        }
    }
    const auto rating = *planned;
    if (!rating || *rating == 0U) {
        if (ours != nullptr) {
            tag->removeFrame(ours);
        }
    } else {
        if (ours == nullptr) {
            auto frame = std::make_unique<TagLib::ID3v2::PopularimeterFrame>();
            frame->setEmail(owner);
            ours = frame.get();
            tag->addFrame(frame.release());
        }
        ours->setRating(popularimeter_byte(*rating));
    }
    if (!file.save()) {
        return std::unexpected(writer_error(core::ErrorCode::backend,
                                            "TagLib failed to save the prepared MP3 rating",
                                            source_plan.raw_path, prepared_raw_path));
    }
    return {};
}

core::Result<void> verify_tags(const MetadataWritePlanSource& plan, const LocalMetadataRead& before,
                               const LocalMetadataRead& after, const std::string& prepared) {
    // A rating change rewrites Windows Media Player's POPM. Check its byte
    // separately and keep checking every other native object as usual.
    using text_writer_detail::CheckedSeparately;
    const auto planned = planned_rating(plan);
    if (planned && *planned && **planned > 0U &&
        after.popularimeter != popularimeter_byte(**planned)) {
        return std::unexpected(
            writer_error(core::ErrorCode::conflict,
                         prepared.empty() ? "an in-place MP3 rating frame differs from the plan"
                                          : "prepared MP3 rating frame differs from the plan",
                         plan.raw_path, prepared));
    }
    return text_writer_detail::verify_text_result(
        mp3_label, before.document, after.document, plan,
        prepared.empty() ? plan.raw_path : prepared, false,
        planned ? CheckedSeparately::popularimeter : CheckedSeparately::none);
}

} // namespace mp3_detail

namespace {

[[nodiscard]] core::Result<void> apply_rating_frames(const MetadataWritePlanSource& source_plan,
                                                     const std::string& prepared_raw_path) {
    if (!planned_rating(source_plan)) {
        return {};
    }
    TagLib::MPEG::File file{prepared_raw_path.c_str(), false};
    if (!file.isValid()) {
        return std::unexpected(writer_error(core::ErrorCode::backend,
                                            "TagLib rejected the prepared MP3 copy",
                                            source_plan.raw_path, prepared_raw_path));
    }
    return mp3_detail::apply_rating_frames_to(source_plan, file, prepared_raw_path);
}

[[nodiscard]] core::Result<void> apply_text_changes(const MetadataWritePlanSource& source_plan,
                                                    const std::string& prepared_raw_path,
                                                    const core::CancellationToken& cancellation) {
    {
        // Closed before the rating frames are written: TagLib finishes its
        // writes only when the file is closed, and a second writer must see
        // the file as this one left it.
        TagLib::MPEG::File file{prepared_raw_path.c_str(), false};
        if (!file.isValid()) {
            return std::unexpected(writer_error(core::ErrorCode::backend,
                                                "TagLib rejected the prepared MP3 copy",
                                                source_plan.raw_path, prepared_raw_path));
        }
        // ID3 carries no Picard-paired totals spellings; every field writes
        // exactly one mapped frame.
        auto applied = text_writer_detail::apply_text_changes_to_properties(
            mp3_label, source_plan, file, prepared_raw_path, cancellation, false);
        if (!applied) {
            return applied;
        }
    }
    return apply_rating_frames(source_plan, prepared_raw_path);
}

core::Result<void> verify_copy(const MetadataWritePlanSource& source_plan,
                               const std::string& prepared_raw_path,
                               const LocalMetadataRead& before, const LocalMetadataRead& after,
                               const core::CancellationToken& cancellation) {
    if (auto text = mp3_detail::verify_tags(source_plan, before, after, prepared_raw_path); !text) {
        return text;
    }
    return preservation_detail::verify_mp3_binary_preservation(source_plan.raw_path,
                                                               prepared_raw_path, cancellation);
}

} // namespace

core::Result<PreparedMp3MetadataWrite>
prepare_mp3_metadata_write_copy(const MetadataWritePlanSource& source_plan,
                                const std::string& prepared_raw_path,
                                const core::CancellationToken& cancellation) {
    return text_writer_detail::prepare_copy({.label = mp3_label,
                                             .adapter = mp3_adapter,
                                             .apply = apply_text_changes,
                                             .verify = verify_copy},
                                            source_plan, prepared_raw_path, cancellation);
}

core::Result<PreparedFlacMetadataWrite>
prepare_qualified_metadata_write_copy(const MetadataWritePlanSource& source_plan,
                                      const std::string& prepared_raw_path,
                                      const core::CancellationToken& cancellation) {
    if (source_plan.artwork && (source_plan.artwork->folder_image || !source_plan.artwork->embed))
        return core::fail(
            core::ErrorCode::invalid_argument,
            "Folder image policy must execute through the journaled metadata committer");
    if (source_plan.artwork) {
        return prepare_composed_metadata_write_copy(source_plan, prepared_raw_path, cancellation);
    }
    if (source_plan.adapter_name == "taglib-wavpack-v1") {
        return prepare_wavpack_metadata_write_copy(source_plan, prepared_raw_path, cancellation);
    }
    if (source_plan.adapter_name == mp3_adapter) {
        return prepare_mp3_metadata_write_copy(source_plan, prepared_raw_path, cancellation);
    }
    if (source_plan.adapter_name == "taglib-vorbis-v1" ||
        source_plan.adapter_name == "taglib-opus-v1") {
        return prepare_ogg_metadata_write_copy(source_plan, prepared_raw_path, cancellation);
    }
    if (source_plan.adapter_name == "taglib-mp4-v1") {
        return prepare_mp4_metadata_write_copy(source_plan, prepared_raw_path, cancellation);
    }
    return prepare_flac_metadata_write_copy(source_plan, prepared_raw_path, cancellation);
}

bool is_qualified_text_adapter(const std::string_view adapter_name) {
    return adapter_name == "taglib-flac-v1" || adapter_name == "taglib-wavpack-v1" ||
           adapter_name == mp3_adapter || adapter_name == "taglib-vorbis-v1" ||
           adapter_name == "taglib-opus-v1" || adapter_name == "taglib-mp4-v1";
}

} // namespace trackknife::metadata
