// SPDX-License-Identifier: GPL-3.0-only

#include "mp4_item_factory_detail.hpp"
#include "trackknife/core/local_file.hpp"
#include "trackknife/metadata/artwork_writers.hpp"

#include "container_preservation_detail.hpp"
#include "text_copy.hpp"
#include "text_writer_detail.hpp"
#include "trackknife/metadata/local_reader.hpp"

#include <attachedpictureframe.h>
#include <flacpicture.h>
#include <id3v2tag.h>
#include <mp4coverart.h>
#include <mp4file.h>
#include <mp4item.h>
#include <mp4tag.h>
#include <mpegfile.h>
#include <opusfile.h>
#include <vorbisfile.h>
#include <xiphcomment.h>

#include <algorithm>
#include <climits>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <utility>
#include <vector>

namespace trackknife::metadata {
namespace {

using text_writer_detail::writer_error;

struct ContainerArtworkFormat {
    std::string_view text_adapter;
    // Pictures surface as unsupported native objects in the text document
    // ("covr", "APIC[:description]"); the text-unchanged check must ignore
    // exactly these while every other native object stays pinned.
    std::string_view artwork_object_prefix;
    std::function<core::Result<void>(const std::string&, const ArtworkWritePlanChange&,
                                     const std::string&, const std::vector<unsigned char>&)>
        apply;
    std::function<core::Result<void>(const std::string&, const std::string&,
                                     const core::CancellationToken&)>
        verify_preservation;
    // Text changes written into the prepared copy, with or without
    // Picard's paired totals spellings (Vorbis comments carry them).
    std::function<core::Result<void>(const MetadataWritePlanSource&, const std::string&,
                                     const core::CancellationToken&)>
        apply_text;
    bool paired_totals{false};
};

[[nodiscard]] core::Result<LocalArtworkInventory>
read_embedded_inventory(const std::string& raw_path, const core::CancellationToken& cancellation) {
    auto policy = default_artwork_inventory_policy();
    policy.external_patterns.clear();
    return read_local_artwork_inventory(raw_path, policy, cancellation);
}

[[nodiscard]] std::vector<TagLib::ID3v2::AttachedPictureFrame*>
apic_frames(TagLib::ID3v2::Tag* tag) {
    std::vector<TagLib::ID3v2::AttachedPictureFrame*> frames;
    if (tag == nullptr) {
        return frames;
    }
    for (auto* frame : tag->frameListMap()["APIC"]) {
        frames.push_back(dynamic_cast<TagLib::ID3v2::AttachedPictureFrame*>(frame));
    }
    return frames;
}

[[nodiscard]] TagLib::ByteVector to_byte_vector(const std::vector<unsigned char>& bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), static_cast<unsigned int>(bytes.size())};
}

[[nodiscard]] core::Result<void> apply_apic_change(const std::string& source,
                                                   const ArtworkWritePlanChange& change,
                                                   const std::string& prepared_raw_path,
                                                   const std::vector<unsigned char>& replacement) {
    TagLib::MPEG::File file{prepared_raw_path.c_str(), false};
    if (!file.isValid()) {
        return std::unexpected(writer_error(core::ErrorCode::backend,
                                            "TagLib rejected the prepared MP3 copy", source,
                                            prepared_raw_path));
    }
    auto* tag = file.ID3v2Tag(true);
    auto frames = apic_frames(tag);
    const auto ordinal = change.target_ordinal;
    switch (change.kind) {
    case ArtworkWritePlanIntentKind::batch:
        return std::unexpected(writer_error(core::ErrorCode::invalid_argument,
                                            "batch is not an individual picture change", source,
                                            prepared_raw_path));
    case ArtworkWritePlanIntentKind::remove:
        if (ordinal >= frames.size() || frames[ordinal] == nullptr) {
            return std::unexpected(writer_error(core::ErrorCode::conflict,
                                                "the targeted APIC frame no longer exists", source,
                                                prepared_raw_path));
        }
        tag->removeFrame(frames[ordinal]);
        break;
    case ArtworkWritePlanIntentKind::replace:
        if (ordinal >= frames.size() || frames[ordinal] == nullptr) {
            return std::unexpected(writer_error(core::ErrorCode::conflict,
                                                "the targeted APIC frame no longer exists", source,
                                                prepared_raw_path));
        }
        // In-place mutation keeps the frame's position, type, and
        // description.
        frames[ordinal]->setMimeType(
            TagLib::String{change.replacement->mime_type, TagLib::String::UTF8});
        frames[ordinal]->setPicture(to_byte_vector(replacement));
        break;
    case ArtworkWritePlanIntentKind::add: {
        auto* frame = new TagLib::ID3v2::AttachedPictureFrame();
        frame->setType(static_cast<TagLib::ID3v2::AttachedPictureFrame::Type>(
            artwork_detail::canonical_picture_type(change.added_role)));
        frame->setMimeType(TagLib::String{change.replacement->mime_type, TagLib::String::UTF8});
        frame->setDescription(TagLib::String{change.added_description, TagLib::String::UTF8});
        frame->setPicture(to_byte_vector(replacement));
        tag->addFrame(frame);
        break;
    }
    }
    if (!file.save()) {
        return std::unexpected(writer_error(core::ErrorCode::backend,
                                            "TagLib could not save the prepared MP3 copy", source,
                                            prepared_raw_path));
    }
    return {};
}

[[nodiscard]] core::Result<void> apply_covr_change(const std::string& source,
                                                   const ArtworkWritePlanChange& change,
                                                   const std::string& prepared_raw_path,
                                                   const std::vector<unsigned char>& replacement) {
    TagLib::MP4::File file{prepared_raw_path.c_str(), false, TagLib::AudioProperties::Average,
                           mp4_detail::FreeFormFactory::instance()};
    if (!file.isValid() || file.tag() == nullptr) {
        return std::unexpected(writer_error(core::ErrorCode::backend,
                                            "TagLib rejected the prepared MP4 copy", source,
                                            prepared_raw_path));
    }
    auto* tag = file.tag();
    auto covers =
        tag->contains("covr") ? tag->item("covr").toCoverArtList() : TagLib::MP4::CoverArtList{};
    const auto ordinal = change.target_ordinal;
    const auto replacement_cover = [&] {
        const auto format = change.replacement->mime_type == "image/png"
                                ? TagLib::MP4::CoverArt::PNG
                                : TagLib::MP4::CoverArt::JPEG;
        return TagLib::MP4::CoverArt{format, to_byte_vector(replacement)};
    };
    switch (change.kind) {
    case ArtworkWritePlanIntentKind::batch:
        return std::unexpected(writer_error(core::ErrorCode::invalid_argument,
                                            "batch is not an individual picture change", source,
                                            prepared_raw_path));
    case ArtworkWritePlanIntentKind::remove:
    case ArtworkWritePlanIntentKind::replace: {
        if (ordinal >= covers.size()) {
            return std::unexpected(writer_error(core::ErrorCode::conflict,
                                                "the targeted covr entry no longer exists", source,
                                                prepared_raw_path));
        }
        TagLib::MP4::CoverArtList rebuilt;
        for (unsigned int index = 0U; index < covers.size(); ++index) {
            if (index == ordinal) {
                if (change.kind == ArtworkWritePlanIntentKind::replace) {
                    rebuilt.append(replacement_cover());
                }
                continue;
            }
            rebuilt.append(covers[index]);
        }
        covers = rebuilt;
        break;
    }
    case ArtworkWritePlanIntentKind::add:
        covers.append(replacement_cover());
        break;
    }
    if (covers.isEmpty()) {
        tag->removeItem("covr");
    } else {
        tag->setItem("covr", TagLib::MP4::Item{covers});
    }
    if (!file.save()) {
        return std::unexpected(writer_error(core::ErrorCode::backend,
                                            "TagLib could not save the prepared MP4 copy", source,
                                            prepared_raw_path));
    }
    return {};
}

// One picture change in an Opus or Vorbis comment -- its pictures
// rebuilt in order, the changed one in its place: a comment has no way to
// change a picture where it stands. A replacement keeps the original's type
// and description; an added picture takes its role's.
[[nodiscard]] core::Result<void> apply_xiph_picture_change(
    const bool opus, const std::string& source, const ArtworkWritePlanChange& change,
    const std::string& prepared_raw_path, const std::vector<unsigned char>& replacement) {
    std::unique_ptr<TagLib::File> file;
    TagLib::Ogg::XiphComment* comment = nullptr;
    if (opus) {
        auto opened = std::make_unique<TagLib::Ogg::Opus::File>(prepared_raw_path.c_str(), false);
        comment = opened->isValid() ? opened->tag() : nullptr;
        file = std::move(opened);
    } else {
        auto opened = std::make_unique<TagLib::Vorbis::File>(prepared_raw_path.c_str(), false);
        comment = opened->isValid() ? opened->tag() : nullptr;
        file = std::move(opened);
    }
    if (comment == nullptr) {
        return std::unexpected(writer_error(core::ErrorCode::backend,
                                            "TagLib rejected the prepared Ogg copy", source,
                                            prepared_raw_path));
    }
    // Copies first: taking a picture out of the comment deletes it. And the
    // list gone before the comment changes: while it is shared, TagLib before
    // 2.1 gives the comment a list that no longer deletes its pictures.
    std::vector<std::unique_ptr<TagLib::FLAC::Picture>> current;
    for (const auto* picture : comment->pictureList()) {
        auto copy = std::make_unique<TagLib::FLAC::Picture>();
        if (picture == nullptr || !copy->parse(picture->render())) {
            return std::unexpected(writer_error(core::ErrorCode::backend,
                                                "an Ogg picture could not be copied", source,
                                                prepared_raw_path));
        }
        current.push_back(std::move(copy));
    }
    const auto ordinal = change.target_ordinal;
    const auto add = change.kind == ArtworkWritePlanIntentKind::add;
    if (change.kind == ArtworkWritePlanIntentKind::batch ||
        (add ? ordinal != current.size() : ordinal >= current.size())) {
        return std::unexpected(writer_error(core::ErrorCode::conflict,
                                            add ? "the Ogg picture count differs from the plan"
                                                : "the targeted Ogg picture no longer exists",
                                            source, prepared_raw_path));
    }
    std::unique_ptr<TagLib::FLAC::Picture> made;
    if (change.kind != ArtworkWritePlanIntentKind::remove) {
        const auto& image = *change.replacement;
        made = std::make_unique<TagLib::FLAC::Picture>();
        made->setType(add ? artwork_detail::canonical_picture_type(change.added_role)
                          : current[ordinal]->type());
        made->setMimeType(TagLib::String{image.mime_type, TagLib::String::UTF8});
        made->setDescription(add ? TagLib::String{change.added_description, TagLib::String::UTF8}
                                 : current[ordinal]->description());
        made->setWidth(static_cast<int>(image.width.value_or(0U)));
        made->setHeight(static_cast<int>(image.height.value_or(0U)));
        made->setColorDepth(0);
        made->setNumColors(0);
        made->setData(to_byte_vector(replacement));
    }
    if (add) {
        current.push_back(std::move(made));
    } else if (made) {
        current[ordinal] = std::move(made);
    } else {
        current.erase(current.begin() + static_cast<std::ptrdiff_t>(ordinal));
    }
    comment->removeAllPictures();
    for (auto& picture : current) {
        comment->addPicture(picture.release());
    }
    if (!file->save()) {
        return std::unexpected(writer_error(core::ErrorCode::backend,
                                            "TagLib could not save the prepared Ogg copy", source,
                                            prepared_raw_path));
    }
    return {};
}

// Text changes through TagLib's properties, for a container whose file
// type opens the prepared copy.
template <typename File, typename... Arguments>
[[nodiscard]] auto text_writer(const std::string_view label, const bool paired_totals,
                               Arguments... arguments) {
    return [label, paired_totals, arguments...](const MetadataWritePlanSource& plan,
                                                const std::string& prepared,
                                                const core::CancellationToken& cancellation) {
        File file{prepared.c_str(), false, arguments...};
        return text_writer_detail::apply_text_changes_to_properties(label, plan, file, prepared,
                                                                    cancellation, paired_totals);
    };
}

[[nodiscard]] const ContainerArtworkFormat& mp3_format() {
    static const ContainerArtworkFormat format{
        .text_adapter = "taglib-mpeg-v1",
        .artwork_object_prefix = "APIC",
        .apply = apply_apic_change,
        .verify_preservation = preservation_detail::verify_mp3_binary_preservation,
        .apply_text = text_writer<TagLib::MPEG::File>("MP3", false),
        .paired_totals = false,
    };
    return format;
}

[[nodiscard]] const ContainerArtworkFormat& mp4_format() {
    static const ContainerArtworkFormat format{
        .text_adapter = "taglib-mp4-v1",
        .artwork_object_prefix = "covr",
        .apply = apply_covr_change,
        .verify_preservation = preservation_detail::verify_mp4_box_preservation,
        .apply_text = text_writer<TagLib::MP4::File>("MP4", false, TagLib::AudioProperties::Average,
                                                     mp4_detail::FreeFormFactory::instance()),
        .paired_totals = false,
    };
    return format;
}

// Covers in Opus and Vorbis comments.
[[nodiscard]] const ContainerArtworkFormat& ogg_format(const bool opus) {
    const auto make = [](const bool is_opus) {
        return ContainerArtworkFormat{
            .text_adapter = is_opus ? "taglib-opus-v1" : "taglib-vorbis-v1",
            // Pictures are no text field of the comment; nothing to set aside.
            .artwork_object_prefix = "METADATA_BLOCK_PICTURE",
            .apply =
                [is_opus](const std::string& source, const ArtworkWritePlanChange& change,
                          const std::string& prepared,
                          const std::vector<unsigned char>& replacement) {
                    return apply_xiph_picture_change(is_opus, source, change, prepared,
                                                     replacement);
                },
            .verify_preservation =
                [is_opus](const std::string& source, const std::string& prepared,
                          const core::CancellationToken& cancellation) {
                    return preservation_detail::verify_ogg_packet_preservation(
                        source, prepared, is_opus, cancellation);
                },
            .apply_text =
                is_opus ? std::function<core::Result<void>(
                              const MetadataWritePlanSource&, const std::string&,
                              const core::CancellationToken&)>{text_writer<TagLib::Ogg::Opus::
                                                                               File>("Ogg", true)}
                        : text_writer<TagLib::Vorbis::File>("Ogg", true),
            .paired_totals = true,
        };
    };
    static const ContainerArtworkFormat opus_format = make(true);
    static const ContainerArtworkFormat vorbis_format = make(false);
    return opus ? opus_format : vorbis_format;
}

// The container whose text adapter this is; none for FLAC, which
// is written by its own rewriter.
[[nodiscard]] const ContainerArtworkFormat* container_format(const std::string_view adapter) {
    for (const auto* format :
         {&mp3_format(), &mp4_format(), &ogg_format(true), &ogg_format(false)}) {
        if (format->text_adapter == adapter) {
            return format;
        }
    }
    return nullptr;
}

core::Result<PreparedArtworkWrite> prepare_artwork(const MetadataWritePlanSource& plan,
                                                   const std::string& prepared,
                                                   const core::CancellationToken& cancellation) {
    if (cancellation.is_cancellation_requested()) {
        return std::unexpected(text_writer_detail::cancelled("artwork", plan.raw_path, prepared));
    }
    const auto fail = [&](const std::string& message) {
        return std::unexpected(
            writer_error(core::ErrorCode::conflict, message, plan.raw_path, prepared));
    };
    if (!plan.artwork || !plan.artwork->embed || plan.artwork->folder_image || !plan.ready() ||
        !plan.observed_revision || plan.expected_revision != plan.observed_revision ||
        plan.raw_path != plan.artwork->raw_media_path || plan.artwork->occurrence_indexes.empty() ||
        plan.adapter_name != text_adapter_for_artwork(plan.artwork->adapter_name) ||
        plan.observed_revision != plan.artwork->observed_media_revision || plan.raw_path.empty() ||
        prepared.empty() || plan.raw_path == prepared ||
        plan.raw_path.find('\0') != std::string::npos || prepared.find('\0') != std::string::npos) {
        return std::unexpected(
            writer_error(core::ErrorCode::invalid_argument,
                         "prepared artwork write requires one complete ready source plan",
                         plan.raw_path, prepared));
    }
    if (auto valid = text_writer_detail::validate_text_changes("metadata", plan, prepared);
        !valid) {
        return std::unexpected(std::move(valid.error()));
    }
    const auto changes = artwork_changes(*plan.artwork);
    for (const auto& change : changes) {
        const auto& image = change.replacement;
        if ((change.kind == ArtworkWritePlanIntentKind::add && change.original) ||
            (image && (!image->width || !image->height || image->byte_size == 0U ||
                       *image->width > INT_MAX || *image->height > INT_MAX ||
                       (image->mime_type != "image/png" && image->mime_type != "image/jpeg")))) {
            return std::unexpected(writer_error(core::ErrorCode::invalid_argument,
                                                "invalid artwork replacement", plan.raw_path,
                                                prepared));
        }
    }
    auto revision = core::observe_local_source_revision(plan.raw_path);
    if (!revision) {
        return std::unexpected(std::move(revision.error()));
    }
    if (*revision != *plan.observed_revision) {
        return fail("source changed after review");
    }
    auto before = read_local_metadata(plan.raw_path, cancellation);
    auto inventory = read_embedded_inventory(plan.raw_path, cancellation);
    if (!before || !inventory) {
        return std::unexpected(!before ? before.error() : inventory.error());
    }
    if (!core::same_file(plan.raw_path, *plan.observed_revision, before->source_revision) ||
        !core::same_file(plan.raw_path, *plan.observed_revision, inventory->media_revision) ||
        before->adapter_name != plan.adapter_name ||
        inventory->embedded_adapter_name != plan.artwork->adapter_name) {
        return fail("source changed after review");
    }
    auto expected = project_artwork_inventory(*inventory, *plan.artwork);
    if (!expected) {
        return std::unexpected(expected.error());
    }
    if (!plan.changes.empty()) {
        auto originals =
            text_writer_detail::verify_plan_originals("metadata", before->document, plan, prepared);
        if (!originals) {
            return std::unexpected(originals.error());
        }
    }
    text_writer_detail::PreparedPathGuard guard{prepared};
    const auto flac = plan.adapter_name == "taglib-flac-v1";
    const auto* format = flac ? nullptr : container_format(plan.adapter_name);
    if (flac) {
        const core::FileDescriptor descriptor{
            ::open(prepared.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600)};
        if (!descriptor.valid()) {
            return fail("could not exclusively create prepared file");
        }
        guard.take_ownership();
        auto rewritten = preservation_detail::rewrite_flac_composed(plan, prepared, cancellation);
        if (!rewritten) {
            return std::unexpected(rewritten.error());
        }
        struct stat status{};
        if (::stat(plan.raw_path.c_str(), &status) != 0 ||
            core::keep_mode(prepared.c_str(), status.st_mode & 07777) != 0) {
            return fail("could not preserve file permissions");
        }
    } else {
        if (format == nullptr) {
            return fail("no artwork writer for this container");
        }
        auto copied = text_writer_detail::copy_source_exclusively(
            "metadata", plan.raw_path, *plan.observed_revision, prepared, cancellation, guard);
        if (!copied) {
            return std::unexpected(copied.error());
        }
        for (const auto& change : changes) {
            if (cancellation.is_cancellation_requested()) {
                return core::fail(core::ErrorCode::cancelled, "artwork preparation cancelled");
            }
            std::vector<unsigned char> bytes;
            if (change.replacement) {
                auto loaded = read_artwork_image_bytes(*change.replacement,
                                                       change.replacement->byte_size, cancellation);
                if (!loaded) {
                    return std::unexpected(loaded.error());
                }
                bytes = std::move(*loaded);
            }
            if (auto applied = format->apply(plan.raw_path, change, prepared, bytes); !applied) {
                return std::unexpected(applied.error());
            }
        }
        if (!plan.changes.empty()) {
            if (auto applied = format->apply_text(plan, prepared, cancellation); !applied) {
                return std::unexpected(applied.error());
            }
        }
        if (core::keep_mode(prepared.c_str(), *copied) != 0) {
            return fail("could not preserve file permissions");
        }
    }
    if (auto settled = text_writer_detail::settle_prepared(prepared, plan.raw_path); !settled) {
        return std::unexpected(std::move(settled.error()));
    }
    auto after = read_local_metadata(prepared, cancellation);
    auto resulting = read_embedded_inventory(prepared, cancellation);
    if (!after || !resulting) {
        return std::unexpected(!after ? after.error() : resulting.error());
    }
    if (plan.changes.empty()) {
        // With no tag edits, even field order and native spellings must survive.
        const auto non_artwork = [format](const MetadataDocument& document) {
            auto objects = document.unsupported_native_objects;
            if (format) {
                std::erase_if(objects, [format](const NativeObjectIdentity& object) {
                    return object.identity.starts_with(format->artwork_object_prefix);
                });
            }
            return objects;
        };
        if (after->document.fields != before->document.fields ||
            non_artwork(after->document) != non_artwork(before->document)) {
            return fail("the prepared artwork write changed the text metadata document");
        }
    } else {
        auto text = text_writer_detail::verify_text_result(
            "metadata", before->document, after->document, plan, prepared,
            flac || format->paired_totals, text_writer_detail::CheckedSeparately::pictures);
        if (!text) {
            return std::unexpected(text.error());
        }
    }
    const auto expected_hash = fingerprint_embedded_artwork_inventory(*expected);
    const auto actual_hash = fingerprint_embedded_artwork_inventory(resulting->items);
    if (!expected_hash || !actual_hash || *expected_hash != *actual_hash ||
        resulting->media_revision != after->source_revision ||
        after->adapter_name != plan.adapter_name ||
        resulting->embedded_adapter_name != plan.artwork->adapter_name) {
        return fail("prepared covers differ from review");
    }
    auto preservation =
        flac ? preservation_detail::verify_flac_binary_preservation(plan, prepared, cancellation)
             : format->verify_preservation(plan.raw_path, prepared, cancellation);
    if (!preservation) {
        return std::unexpected(preservation.error());
    }
    auto observed = core::observe_local_source_revision(plan.raw_path);
    if (!observed || *observed != *plan.observed_revision) {
        return fail("source changed while preparing metadata");
    }
    if (cancellation.is_cancellation_requested()) {
        return core::fail(core::ErrorCode::cancelled, "metadata preparation cancelled");
    }
    guard.release();
    return PreparedArtworkWrite{.source_raw_path = plan.raw_path,
                                .prepared_raw_path = prepared,
                                .source_revision = *observed,
                                .prepared_revision = after->source_revision,
                                .document = std::move(after->document),
                                .inventory = std::move(*resulting)};
}

} // namespace

core::Result<PreparedFlacMetadataWrite>
prepare_composed_metadata_write_copy(const MetadataWritePlanSource& plan,
                                     const std::string& prepared,
                                     const core::CancellationToken& cancellation) {
    auto copy = prepare_artwork(plan, prepared, cancellation);
    if (!copy) {
        return std::unexpected(std::move(copy.error()));
    }
    return PreparedFlacMetadataWrite{.source_raw_path = std::move(copy->source_raw_path),
                                     .prepared_raw_path = std::move(copy->prepared_raw_path),
                                     .source_revision = copy->source_revision,
                                     .prepared_revision = copy->prepared_revision,
                                     .document = std::move(copy->document),
                                     .field_change_count = plan.changes.size()};
}

core::Result<PreparedArtworkWrite>
prepare_qualified_artwork_write_copy(const ArtworkWritePlanSource& source,
                                     const std::string& prepared,
                                     const core::CancellationToken& cancellation) {
    if (source.folder_image || !source.embed)
        return core::fail(
            core::ErrorCode::invalid_argument,
            "Folder image policy must execute through the journaled artwork committer");
    auto merged = merge_artwork_write_plan(
        {}, ArtworkWritePlan{.sources = {source},
                             .logical_intent_count = source.occurrence_indexes.size()});
    if (!merged) {
        return std::unexpected(std::move(merged.error()));
    }
    return prepare_artwork(merged->sources.front(), prepared, cancellation);
}

} // namespace trackknife::metadata
