// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/metadata/ogg_writer.hpp"

#include "container_preservation_detail.hpp"
#include "ogg_stream_detail.hpp"
#include "text_copy.hpp"
#include "text_writer_detail.hpp"

#include <opusfile.h>
#include <vorbisfile.h>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace trackknife::metadata {
namespace {

using text_writer_detail::writer_error;

constexpr std::string_view ogg_label = "Ogg";
constexpr std::string_view vorbis_adapter = "taglib-vorbis-v1";
constexpr std::string_view opus_adapter = "taglib-opus-v1";
constexpr std::string_view vorbis_comment_magic = "\x03vorbis";
constexpr std::string_view opus_comment_magic = "OpusTags";

[[nodiscard]] bool packet_starts_with(const std::vector<unsigned char>& packet,
                                      const std::string_view magic) {
    return packet.size() >= magic.size() && std::equal(magic.begin(), magic.end(), packet.begin());
}

} // namespace

namespace preservation_detail {

// The qualification proof: every logical packet except the comment packet
// (index 1 in both Vorbis and Opus streams) is byte-identical, the comment
// packet keeps its codec magic on both sides, and the packet counts match.
core::Result<void> verify_ogg_packet_preservation(const std::string& source_raw_path,
                                                  const std::string& prepared_raw_path,
                                                  const bool opus,
                                                  const core::CancellationToken& cancellation) {
    auto source_bytes = text_writer_detail::read_file_bytes("an Ogg", source_raw_path,
                                                            source_raw_path, prepared_raw_path);
    if (!source_bytes) {
        return std::unexpected(std::move(source_bytes.error()));
    }
    if (cancellation.is_cancellation_requested()) {
        return std::unexpected(
            text_writer_detail::cancelled(ogg_label, source_raw_path, prepared_raw_path));
    }
    auto prepared_bytes = text_writer_detail::read_file_bytes("an Ogg", prepared_raw_path,
                                                              source_raw_path, prepared_raw_path);
    if (!prepared_bytes) {
        return std::unexpected(std::move(prepared_bytes.error()));
    }
    const auto malformed = writer_error(core::ErrorCode::backend,
                                        "the Ogg stream is not a single well-formed bitstream",
                                        source_raw_path, prepared_raw_path);
    auto source_stream = ogg_stream_detail::parse_packet_stream(*source_bytes, malformed);
    if (!source_stream) {
        return std::unexpected(std::move(source_stream.error()));
    }
    auto prepared_stream = ogg_stream_detail::parse_packet_stream(*prepared_bytes, malformed);
    if (!prepared_stream) {
        return std::unexpected(std::move(prepared_stream.error()));
    }
    const auto minimum_packets = opus ? 2U : 3U;
    if (source_stream->packets.size() < minimum_packets ||
        source_stream->packets.size() != prepared_stream->packets.size()) {
        return std::unexpected(writer_error(core::ErrorCode::conflict,
                                            "prepared Ogg packet count differs from the source",
                                            source_raw_path, prepared_raw_path));
    }
    const auto comment_magic = opus ? opus_comment_magic : vorbis_comment_magic;
    if (!packet_starts_with(source_stream->packets[1], comment_magic) ||
        !packet_starts_with(prepared_stream->packets[1], comment_magic)) {
        return std::unexpected(writer_error(core::ErrorCode::backend,
                                            "the Ogg comment packet is not where expected",
                                            source_raw_path, prepared_raw_path));
    }
    for (std::size_t index = 0U; index < source_stream->packets.size(); ++index) {
        if (index == 1U) {
            continue;
        }
        if (source_stream->packets[index] != prepared_stream->packets[index]) {
            return std::unexpected(
                writer_error(core::ErrorCode::conflict,
                             "a prepared Ogg packet differs from the source outside the comment",
                             source_raw_path, prepared_raw_path));
        }
    }
    return {};
}

} // namespace preservation_detail

namespace {

using preservation_detail::verify_ogg_packet_preservation;

// The cover entries of an Ogg file's comment packet.
[[nodiscard]] core::Result<std::vector<std::string>>
file_cover_entries(const std::string& raw_path, const bool opus, const std::string& source_raw_path,
                   const std::string& prepared_raw_path) {
    auto bytes =
        text_writer_detail::read_file_bytes("an Ogg", raw_path, source_raw_path, prepared_raw_path);
    if (!bytes) {
        return std::unexpected(std::move(bytes.error()));
    }
    const auto malformed = writer_error(core::ErrorCode::backend,
                                        "the Ogg stream is not a single well-formed bitstream",
                                        source_raw_path, prepared_raw_path);
    auto stream = ogg_stream_detail::parse_packet_stream(*bytes, malformed);
    if (!stream) {
        return std::unexpected(std::move(stream.error()));
    }
    const auto magic = opus ? opus_comment_magic : vorbis_comment_magic;
    if (stream->packets.size() < 2U || !packet_starts_with(stream->packets[1], magic)) {
        return std::unexpected(writer_error(core::ErrorCode::backend,
                                            "the Ogg comment packet is not where expected",
                                            source_raw_path, prepared_raw_path));
    }
    auto entries = ogg_stream_detail::comment_entries(stream->packets[1], magic.size());
    if (!entries) {
        return std::unexpected(writer_error(core::ErrorCode::backend,
                                            "the Ogg comment packet is malformed", source_raw_path,
                                            prepared_raw_path));
    }
    return ogg_stream_detail::cover_entries(*entries);
}

// A tag write keeps the file's covers as they were. Where the
// library writing the comment dropped or changed one -- a picture it could
// not read is not written back -- the source's cover entries are put back
// as they were stored, and a copy that still differs is refused: a cover is
// never lost to a tag write.
[[nodiscard]] core::Result<void> keep_covers(const std::string& source_raw_path,
                                             const std::string& prepared_raw_path,
                                             const bool opus) {
    auto source = file_cover_entries(source_raw_path, opus, source_raw_path, prepared_raw_path);
    if (!source) {
        return std::unexpected(std::move(source.error()));
    }
    auto prepared = file_cover_entries(prepared_raw_path, opus, source_raw_path, prepared_raw_path);
    if (!prepared) {
        return std::unexpected(std::move(prepared.error()));
    }
    if (ogg_stream_detail::same_covers(*source, *prepared)) {
        return {};
    }
    std::unique_ptr<TagLib::File> file;
    TagLib::Ogg::XiphComment* comment = nullptr;
    if (opus) {
        auto opened = std::make_unique<TagLib::Ogg::Opus::File>(prepared_raw_path.c_str(), false);
        comment = opened->tag();
        file = std::move(opened);
    } else {
        auto opened = std::make_unique<TagLib::Vorbis::File>(prepared_raw_path.c_str(), false);
        comment = opened->tag();
        file = std::move(opened);
    }
    if (!file->isValid() || comment == nullptr) {
        return std::unexpected(writer_error(core::ErrorCode::backend,
                                            "TagLib rejected the prepared Ogg copy",
                                            source_raw_path, prepared_raw_path));
    }
    comment->removeAllPictures();
    for (const auto* key : {"METADATA_BLOCK_PICTURE", "COVERART", "COVERARTMIME"}) {
        comment->removeFields(key);
    }
    for (const auto& entry : *source) {
        const auto equals = entry.find('=');
        comment->addField(TagLib::String{entry.substr(0U, equals), TagLib::String::UTF8},
                          TagLib::String{entry.substr(equals + 1U), TagLib::String::UTF8}, false);
    }
    if (!file->save()) {
        return std::unexpected(writer_error(core::ErrorCode::io,
                                            "putting the covers back into the Ogg copy failed",
                                            source_raw_path, prepared_raw_path));
    }
    file.reset();
    prepared = file_cover_entries(prepared_raw_path, opus, source_raw_path, prepared_raw_path);
    if (!prepared) {
        return std::unexpected(std::move(prepared.error()));
    }
    if (!ogg_stream_detail::same_covers(*source, *prepared)) {
        return std::unexpected(writer_error(core::ErrorCode::conflict,
                                            "the file's cover would be lost by this tag write",
                                            source_raw_path, prepared_raw_path));
    }
    return {};
}

[[nodiscard]] core::Result<void> apply_text_changes(const MetadataWritePlanSource& source_plan,
                                                    const std::string& prepared_raw_path,
                                                    const bool opus,
                                                    const core::CancellationToken& cancellation) {
    std::unique_ptr<TagLib::File> file;
    if (opus) {
        file = std::make_unique<TagLib::Ogg::Opus::File>(prepared_raw_path.c_str(), false);
    } else {
        file = std::make_unique<TagLib::Vorbis::File>(prepared_raw_path.c_str(), false);
    }
    if (!file->isValid()) {
        return std::unexpected(writer_error(core::ErrorCode::backend,
                                            "TagLib rejected the prepared Ogg copy",
                                            source_plan.raw_path, prepared_raw_path));
    }
    // Vorbis comments carry the Picard-paired totals spellings exactly like
    // native FLAC, so paired writing stays on.
    return text_writer_detail::apply_text_changes_to_properties(
        ogg_label, source_plan, *file, prepared_raw_path, cancellation, true);
}

core::Result<void> write_comments(const MetadataWritePlanSource& plan, const std::string& prepared,
                                  const core::CancellationToken& cancellation) {
    const bool opus = plan.adapter_name == opus_adapter;
    if (auto applied = apply_text_changes(plan, prepared, opus, cancellation); !applied) {
        return applied;
    }
    return keep_covers(plan.raw_path, prepared, opus);
}

core::Result<void> verify_copy(const MetadataWritePlanSource& source_plan,
                               const std::string& prepared_raw_path,
                               const LocalMetadataRead& before, const LocalMetadataRead& after,
                               const core::CancellationToken& cancellation) {
    auto text = text_writer_detail::verify_text_result(ogg_label, before.document, after.document,
                                                       source_plan, prepared_raw_path);
    if (!text) {
        return text;
    }
    return verify_ogg_packet_preservation(source_plan.raw_path, prepared_raw_path,
                                          source_plan.adapter_name == opus_adapter, cancellation);
}

} // namespace

core::Result<PreparedOggMetadataWrite>
prepare_ogg_metadata_write_copy(const MetadataWritePlanSource& source_plan,
                                const std::string& prepared_raw_path,
                                const core::CancellationToken& cancellation) {
    return text_writer_detail::prepare_copy({.label = ogg_label,
                                             .adapter = vorbis_adapter,
                                             .apply = write_comments,
                                             .verify = verify_copy,
                                             .alternate_adapter = opus_adapter},
                                            source_plan, prepared_raw_path, cancellation);
}

} // namespace trackknife::metadata
