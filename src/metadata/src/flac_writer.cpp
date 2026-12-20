// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/metadata/flac_writer.hpp"

#include "container_preservation_detail.hpp"
#include "text_copy.hpp"
#include "text_writer_detail.hpp"

#include "trackknife/metadata/flac_mapping.hpp"
#include "trackknife/metadata/local_reader.hpp"

#include <flacfile.h>
#include <flacpicture.h>
#include <tpropertymap.h>
#include <tstring.h>
#include <xiphcomment.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace trackknife::metadata {
namespace {

constexpr std::size_t comparison_buffer_size = 64U * 1024U;
constexpr std::size_t maximum_metadata_blocks = 4'096U;
constexpr std::uint8_t padding_block_type = 1U;
constexpr std::uint8_t vorbis_comment_block_type = 4U;
constexpr std::uint8_t picture_block_type = 6U;

using artwork_detail::canonical_picture_type;
using text_writer_detail::writer_error;

[[nodiscard]] core::Error cancelled(const std::string& source_raw_path,
                                    const std::string& prepared_raw_path) {
    return text_writer_detail::cancelled("FLAC", source_raw_path, prepared_raw_path);
}

struct FlacBlock {
    std::uint8_t type{0U};
    std::uint64_t data_offset{0U};
    std::uint64_t length{0U};
};

struct FlacLayout {
    std::vector<FlacBlock> blocks;
    std::uint64_t audio_offset{0U};
    std::uint64_t file_size{0U};
};

[[nodiscard]] core::Result<FlacLayout> parse_flac_layout(const std::string& raw_path,
                                                         const std::string& source_raw_path,
                                                         const std::string& prepared_raw_path) {
    std::ifstream input{std::filesystem::path{raw_path}, std::ios::binary};
    if (!input) {
        return std::unexpected(writer_error(core::ErrorCode::io,
                                            "opening FLAC layout for verification failed",
                                            source_raw_path, prepared_raw_path));
    }
    input.seekg(0, std::ios::end);
    const auto end = input.tellg();
    if (end < 0) {
        return std::unexpected(writer_error(core::ErrorCode::io, "reading FLAC layout size failed",
                                            source_raw_path, prepared_raw_path));
    }
    const auto file_size = static_cast<std::uint64_t>(end);
    input.seekg(0, std::ios::beg);
    std::array<unsigned char, 4> marker{};
    input.read(reinterpret_cast<char*>(marker.data()), static_cast<std::streamsize>(marker.size()));
    if (!input || marker != std::array<unsigned char, 4>{'f', 'L', 'a', 'C'}) {
        return std::unexpected(writer_error(core::ErrorCode::unsupported,
                                            "metadata writer requires native FLAC", source_raw_path,
                                            prepared_raw_path));
    }

    FlacLayout layout{.blocks = {}, .audio_offset = 0U, .file_size = file_size};
    std::uint64_t offset = marker.size();
    std::size_t block_count = 0U;
    bool last = false;
    while (!last) {
        if (block_count == maximum_metadata_blocks) {
            return std::unexpected(writer_error(core::ErrorCode::limit_exceeded,
                                                "FLAC metadata block count exceeds the write limit",
                                                source_raw_path, prepared_raw_path));
        }
        ++block_count;
        std::array<unsigned char, 4> header{};
        input.read(reinterpret_cast<char*>(header.data()),
                   static_cast<std::streamsize>(header.size()));
        if (!input) {
            return std::unexpected(writer_error(core::ErrorCode::backend,
                                                "FLAC metadata block header is truncated",
                                                source_raw_path, prepared_raw_path));
        }
        last = (header[0] & 0x80U) != 0U;
        const auto type = static_cast<std::uint8_t>(header[0] & 0x7FU);
        const auto length = (static_cast<std::uint64_t>(header[1]) << 16U) |
                            (static_cast<std::uint64_t>(header[2]) << 8U) |
                            static_cast<std::uint64_t>(header[3]);
        offset += header.size();
        if (offset > file_size || length > file_size - offset) {
            return std::unexpected(writer_error(core::ErrorCode::backend,
                                                "FLAC metadata block payload is truncated",
                                                source_raw_path, prepared_raw_path));
        }
        layout.blocks.push_back(FlacBlock{.type = type, .data_offset = offset, .length = length});
        offset += length;
        input.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
        if (!input) {
            return std::unexpected(writer_error(core::ErrorCode::backend,
                                                "seeking across FLAC metadata failed",
                                                source_raw_path, prepared_raw_path));
        }
    }
    layout.audio_offset = offset;
    return layout;
}

[[nodiscard]] core::Result<void>
compare_region(std::ifstream& source, const std::uint64_t source_offset, std::ifstream& prepared,
               const std::uint64_t prepared_offset, const std::uint64_t length,
               const std::string_view identity, const std::string& source_raw_path,
               const std::string& prepared_raw_path, const core::CancellationToken& cancellation) {
    source.seekg(static_cast<std::streamoff>(source_offset), std::ios::beg);
    prepared.seekg(static_cast<std::streamoff>(prepared_offset), std::ios::beg);
    if (!source || !prepared) {
        return std::unexpected(writer_error(core::ErrorCode::io,
                                            "seeking FLAC preservation regions failed",
                                            source_raw_path, prepared_raw_path));
    }
    std::array<char, comparison_buffer_size> source_buffer{};
    std::array<char, comparison_buffer_size> prepared_buffer{};
    std::uint64_t compared = 0U;
    while (compared < length) {
        if (cancellation.is_cancellation_requested()) {
            return std::unexpected(cancelled(source_raw_path, prepared_raw_path));
        }
        const auto amount = static_cast<std::size_t>(
            std::min<std::uint64_t>(source_buffer.size(), length - compared));
        source.read(source_buffer.data(), static_cast<std::streamsize>(amount));
        prepared.read(prepared_buffer.data(), static_cast<std::streamsize>(amount));
        if (source.gcount() != static_cast<std::streamsize>(amount) ||
            prepared.gcount() != static_cast<std::streamsize>(amount)) {
            return std::unexpected(writer_error(core::ErrorCode::io,
                                                "reading FLAC preservation regions failed",
                                                source_raw_path, prepared_raw_path));
        }
        if (!std::equal(source_buffer.begin(), source_buffer.begin() + amount,
                        prepared_buffer.begin())) {
            return std::unexpected(
                writer_error(core::ErrorCode::conflict,
                             "prepared FLAC changed preserved " + std::string{identity},
                             source_raw_path, prepared_raw_path));
        }
        compared += amount;
    }
    return {};
}

} // namespace

core::Result<void>
preservation_detail::verify_flac_binary_preservation(const MetadataWritePlanSource& plan,
                                                     const std::string& prepared_raw_path,
                                                     const core::CancellationToken& cancellation) {
    const auto& source_raw_path = plan.raw_path;
    auto source_layout = parse_flac_layout(source_raw_path, source_raw_path, prepared_raw_path);
    if (!source_layout) {
        return std::unexpected(std::move(source_layout.error()));
    }
    auto prepared_layout = parse_flac_layout(prepared_raw_path, source_raw_path, prepared_raw_path);
    if (!prepared_layout) {
        return std::unexpected(std::move(prepared_layout.error()));
    }
    // A picture's inventory omits native fields such as color depth. Compare
    // every untouched block byte for byte, even after removals shift ordinals.
    std::set<std::size_t> changed_before;
    std::set<std::size_t> changed_after;
    if (plan.artwork) {
        const auto changes = artwork_changes(*plan.artwork);
        std::size_t removed = 0;
        // Original targets are in descending order. Additions already use final ordinals.
        for (const auto& change : changes | std::views::reverse) {
            if (change.kind == ArtworkWritePlanIntentKind::add) {
                changed_after.insert(change.target_ordinal);
                continue;
            }
            changed_before.insert(change.target_ordinal);
            if (change.kind == ArtworkWritePlanIntentKind::remove) {
                ++removed;
            } else {
                changed_after.insert(change.target_ordinal - removed);
            }
        }
    }
    const auto keep_preserved = [&](FlacLayout& layout, const auto& changed) {
        std::size_t ordinal = 0;
        std::erase_if(layout.blocks, [&](const FlacBlock& block) {
            return block.type == padding_block_type ||
                   (block.type == vorbis_comment_block_type && !plan.changes.empty()) ||
                   (block.type == picture_block_type && changed.contains(ordinal++));
        });
    };
    keep_preserved(*source_layout, changed_before);
    keep_preserved(*prepared_layout, changed_after);
    if (source_layout->blocks.size() != prepared_layout->blocks.size()) {
        return std::unexpected(writer_error(core::ErrorCode::conflict,
                                            "prepared FLAC changed preserved metadata blocks",
                                            source_raw_path, prepared_raw_path));
    }

    std::ifstream source{std::filesystem::path{source_raw_path}, std::ios::binary};
    std::ifstream prepared{std::filesystem::path{prepared_raw_path}, std::ios::binary};
    if (!source || !prepared) {
        return std::unexpected(writer_error(core::ErrorCode::io,
                                            "opening FLAC preservation streams failed",
                                            source_raw_path, prepared_raw_path));
    }
    for (std::size_t index = 0U; index < source_layout->blocks.size(); ++index) {
        const auto& source_block = source_layout->blocks[index];
        const auto& prepared_block = prepared_layout->blocks[index];
        if (source_block.type != prepared_block.type ||
            source_block.length != prepared_block.length) {
            return std::unexpected(writer_error(core::ErrorCode::conflict,
                                                "prepared FLAC changed a preserved metadata block",
                                                source_raw_path, prepared_raw_path));
        }
        auto compared =
            compare_region(source, source_block.data_offset, prepared, prepared_block.data_offset,
                           source_block.length, "metadata block", source_raw_path,
                           prepared_raw_path, cancellation);
        if (!compared) {
            return compared;
        }
    }
    const auto source_audio_size = source_layout->file_size - source_layout->audio_offset;
    const auto prepared_audio_size = prepared_layout->file_size - prepared_layout->audio_offset;
    if (source_audio_size != prepared_audio_size) {
        return std::unexpected(writer_error(core::ErrorCode::conflict,
                                            "prepared FLAC changed compressed audio size",
                                            source_raw_path, prepared_raw_path));
    }
    return compare_region(source, source_layout->audio_offset, prepared,
                          prepared_layout->audio_offset, source_audio_size, "compressed audio",
                          source_raw_path, prepared_raw_path, cancellation);
}

namespace {
[[nodiscard]] core::Result<void> apply_text_changes(const MetadataWritePlanSource& source_plan,
                                                    const std::string& prepared_raw_path,
                                                    const core::CancellationToken& cancellation) {
    TagLib::FLAC::File file{prepared_raw_path.c_str(), false};
    if (!file.isValid()) {
        return std::unexpected(writer_error(core::ErrorCode::backend,
                                            "TagLib rejected the prepared FLAC copy",
                                            source_plan.raw_path, prepared_raw_path));
    }
    return text_writer_detail::apply_text_changes_to_properties("FLAC", source_plan, file,
                                                                prepared_raw_path, cancellation);
}

core::Result<void> verify_copy(const MetadataWritePlanSource& source_plan,
                               const std::string& prepared_raw_path,
                               const LocalMetadataRead& before, const LocalMetadataRead& after,
                               const core::CancellationToken& cancellation) {
    auto text = text_writer_detail::verify_text_result("FLAC", before.document, after.document,
                                                       source_plan, prepared_raw_path);
    if (!text) {
        return text;
    }
    return preservation_detail::verify_flac_binary_preservation(source_plan, prepared_raw_path,
                                                                cancellation);
}

} // namespace

core::Result<PreparedFlacMetadataWrite>
prepare_flac_metadata_write_copy(const MetadataWritePlanSource& source_plan,
                                 const std::string& prepared_raw_path,
                                 const core::CancellationToken& cancellation) {
    return text_writer_detail::prepare_copy({.label = "FLAC",
                                             .adapter = "taglib-flac-v1",
                                             .apply = apply_text_changes,
                                             .verify = verify_copy},
                                            source_plan, prepared_raw_path, cancellation);
}

core::Result<void>
preservation_detail::rewrite_flac_composed(const MetadataWritePlanSource& plan,
                                           const std::string& prepared,
                                           const core::CancellationToken& cancellation) {
    const auto& artwork = *plan.artwork;
    auto layout = parse_flac_layout(plan.raw_path, plan.raw_path, prepared);
    if (!layout) {
        return std::unexpected(layout.error());
    }
    TagLib::FLAC::File file{plan.raw_path.c_str(), false};
    if (!file.isValid()) {
        return std::unexpected(
            writer_error(core::ErrorCode::backend, "invalid FLAC source", plan.raw_path, prepared));
    }
    // Apply properties in memory. The native stream writer below owns serialization.
    struct MemoryProperties {
        TagLib::FLAC::File& file;
        auto properties() { return file.properties(); }
        auto setProperties(const TagLib::PropertyMap& properties) {
            return file.setProperties(properties);
        }
        bool save() { return true; }
    } memory{file};
    if (!plan.changes.empty()) {
        auto changed = text_writer_detail::apply_text_changes_to_properties("FLAC", plan, memory,
                                                                            prepared, cancellation);
        if (!changed) {
            return changed;
        }
    }
    struct Block {
        std::uint8_t type;
        std::uint64_t offset;
        std::uint64_t length;
        std::optional<TagLib::ByteVector> bytes;
    };
    std::vector<Block> blocks;
    const auto changes = artwork_changes(artwork);
    const auto pictures = file.pictureList();
    if (std::ranges::count(layout->blocks, picture_block_type, &FlacBlock::type) !=
        static_cast<std::ptrdiff_t>(pictures.size())) {
        return std::unexpected(writer_error(core::ErrorCode::conflict,
                                            "FLAC picture blocks differ from the readable pictures",
                                            plan.raw_path, prepared));
    }
    const auto payload =
        [&](const ArtworkWritePlanChange& change) -> core::Result<TagLib::ByteVector> {
        auto bytes = read_artwork_image_bytes(*change.replacement, change.replacement->byte_size,
                                              cancellation);
        if (!bytes) {
            return std::unexpected(bytes.error());
        }
        const auto add = change.kind == ArtworkWritePlanIntentKind::add;
        if (!add && (change.target_ordinal >= pictures.size() ||
                     pictures[static_cast<unsigned int>(change.target_ordinal)] == nullptr)) {
            return std::unexpected(writer_error(
                core::ErrorCode::conflict, "FLAC source no longer contains the planned picture",
                plan.raw_path, prepared));
        }
        const auto* original =
            add ? nullptr : pictures[static_cast<unsigned int>(change.target_ordinal)];
        TagLib::FLAC::Picture picture;
        picture.setType(add ? canonical_picture_type(change.added_role) : original->type());
        picture.setDescription(add ? TagLib::String{change.added_description, TagLib::String::UTF8}
                                   : original->description());
        picture.setMimeType(TagLib::String{change.replacement->mime_type, TagLib::String::UTF8});
        picture.setWidth(static_cast<int>(*change.replacement->width));
        picture.setHeight(static_cast<int>(*change.replacement->height));
        picture.setData(TagLib::ByteVector{reinterpret_cast<const char*>(bytes->data()),
                                           static_cast<unsigned int>(bytes->size())});
        return picture.render();
    };
    std::size_t ordinal = 0;
    std::optional<std::size_t> insertion;
    bool comment_written = false;
    for (const auto& block : layout->blocks) {
        if (cancellation.is_cancellation_requested()) {
            return std::unexpected(cancelled(plan.raw_path, prepared));
        }
        if (block.type == vorbis_comment_block_type && !plan.changes.empty()) {
            if (comment_written) {
                return std::unexpected(writer_error(core::ErrorCode::unsupported,
                                                    "multiple FLAC comment blocks", plan.raw_path,
                                                    prepared));
            }
            blocks.push_back({block.type, 0, 0, file.xiphComment()->render(false)});
            comment_written = true;
            continue;
        }
        if (block.type == padding_block_type && !insertion) {
            insertion = blocks.size();
        }
        if (block.type == picture_block_type) {
            insertion = blocks.size() + 1U;
            const auto change = std::ranges::find_if(changes, [&](const auto& candidate) {
                return candidate.kind != ArtworkWritePlanIntentKind::add &&
                       candidate.target_ordinal == ordinal;
            });
            ++ordinal;
            if (change != changes.end()) {
                if (change->kind == ArtworkWritePlanIntentKind::remove) {
                    insertion = blocks.size();
                    continue;
                }
                auto rendered = payload(*change);
                if (!rendered) {
                    return std::unexpected(rendered.error());
                }
                blocks.push_back({block.type, 0, 0, std::move(*rendered)});
                continue;
            }
        }
        blocks.push_back({block.type, block.data_offset, block.length, std::nullopt});
    }
    if (!plan.changes.empty() && !comment_written) {
        blocks.push_back({vorbis_comment_block_type, 0, 0, file.xiphComment()->render(false)});
    }
    auto position = insertion.value_or(blocks.size());
    for (const auto& change : changes) {
        if (change.kind != ArtworkWritePlanIntentKind::add) {
            continue;
        }
        auto rendered = payload(change);
        if (!rendered) {
            return std::unexpected(rendered.error());
        }
        blocks.insert(blocks.begin() + static_cast<std::ptrdiff_t>(position++),
                      Block{picture_block_type, 0, 0, std::move(*rendered)});
    }
    std::ifstream input{std::filesystem::path{plan.raw_path}, std::ios::binary};
    std::ofstream output{std::filesystem::path{prepared}, std::ios::binary | std::ios::trunc};
    if (!input || !output) {
        return std::unexpected(writer_error(core::ErrorCode::io, "opening FLAC streams failed",
                                            plan.raw_path, prepared));
    }
    output.write("fLaC", 4);
    std::array<char, comparison_buffer_size> buffer{};
    const auto copy = [&](std::uint64_t offset, std::uint64_t length) -> core::Result<void> {
        input.seekg(static_cast<std::streamoff>(offset));
        while (length > 0) {
            if (cancellation.is_cancellation_requested()) {
                return std::unexpected(cancelled(plan.raw_path, prepared));
            }
            const auto amount =
                static_cast<std::streamsize>(std::min<std::uint64_t>(length, buffer.size()));
            input.read(buffer.data(), amount);
            output.write(buffer.data(), amount);
            if (!input || !output) {
                return std::unexpected(writer_error(core::ErrorCode::io, "copying FLAC data failed",
                                                    plan.raw_path, prepared));
            }
            length -= static_cast<std::uint64_t>(amount);
        }
        return {};
    };
    for (std::size_t index = 0; index < blocks.size(); ++index) {
        const auto& block = blocks[index];
        const auto length =
            block.bytes ? static_cast<std::uint64_t>(block.bytes->size()) : block.length;
        if (length > 0xffffffU) {
            return std::unexpected(writer_error(core::ErrorCode::limit_exceeded,
                                                "FLAC metadata block too large", plan.raw_path,
                                                prepared));
        }
        const std::array<unsigned char, 4> header{
            static_cast<unsigned char>(block.type | (index + 1 == blocks.size() ? 0x80U : 0)),
            static_cast<unsigned char>(length >> 16U), static_cast<unsigned char>(length >> 8U),
            static_cast<unsigned char>(length)};
        output.write(reinterpret_cast<const char*>(header.data()), 4);
        if (block.bytes) {
            output.write(block.bytes->data(), static_cast<std::streamsize>(block.bytes->size()));
        } else {
            auto copied = copy(block.offset, length);
            if (!copied) {
                return copied;
            }
        }
    }
    auto copied = copy(layout->audio_offset, layout->file_size - layout->audio_offset);
    if (!copied) {
        return copied;
    }
    output.close();
    if (!output) {
        return std::unexpected(writer_error(core::ErrorCode::io, "finishing FLAC output failed",
                                            plan.raw_path, prepared));
    }
    return {};
}

TagLib::FLAC::Picture::Type artwork_detail::canonical_picture_type(const ArtworkRole role) {
    using Picture = TagLib::FLAC::Picture;
    switch (role) {
    case ArtworkRole::front:
        return Picture::FrontCover;
    case ArtworkRole::back:
        return Picture::BackCover;
    case ArtworkRole::artist:
        return Picture::Artist;
    case ArtworkRole::disc:
        return Picture::Media;
    case ArtworkRole::icon:
        return Picture::FileIcon;
    case ArtworkRole::other:
        return Picture::Other;
    }
    return Picture::Other;
}

} // namespace trackknife::metadata
