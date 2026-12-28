// SPDX-License-Identifier: GPL-3.0-only

#include "container_preservation_detail.hpp"
#include "trackknife/metadata/artwork_write_plan.hpp"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace trackknife::metadata {
namespace {
core::Error conflict(const std::string& path, const std::string& message) {
    return {.code = core::ErrorCode::conflict, .message = message, .context = {{"source", path}}};
}
} // namespace

std::vector<ArtworkWritePlanChange> artwork_changes(const ArtworkWritePlanSource& source) {
    std::vector<ArtworkWritePlanChange> changes{source.change};
    changes.insert(changes.end(), source.additional_changes.begin(),
                   source.additional_changes.end());
    return changes;
}

core::Result<std::vector<ArtworkInventoryItem>>
project_artwork_inventory(const LocalArtworkInventory& inventory,
                          const ArtworkWritePlanSource& source) {
    auto projected = inventory.items;
    std::optional<std::size_t> previous_target;
    bool adding = false;
    for (const auto& change : artwork_changes(source)) {
        const auto ordinal = change.target_ordinal;
        if (change.kind == ArtworkWritePlanIntentKind::add) {
            adding = true;
            if (!change.replacement || ordinal != projected.size() || projected.size() >= 64U) {
                return std::unexpected(
                    conflict(source.raw_media_path,
                             "invalid artwork insertion point or artwork count limit"));
            }
            const auto& replacement = *change.replacement;
            if (std::ranges::any_of(projected, [&](const auto& item) {
                    return item.content_fingerprint == replacement.content_fingerprint;
                })) {
                return std::unexpected(
                    conflict(source.raw_media_path, "added image already exists"));
            }
            const auto covr = inventory.embedded_adapter_name == "taglib-mp4-covr-v1";
            if (covr && !change.added_description.empty()) {
                return core::fail(core::ErrorCode::unsupported,
                                  "MP4 covr entries cannot carry a picture description");
            }
            projected.push_back(ArtworkInventoryItem{
                .role = covr ? ArtworkRole::front : change.added_role,
                .native_type = covr ? std::string{}
                                    : TagLib::FLAC::Picture::typeToString(
                                          artwork_detail::canonical_picture_type(change.added_role))
                                          .to8Bit(true),
                .mime_type = replacement.mime_type,
                .description = covr ? std::string{} : change.added_description,
                .width = replacement.width,
                .height = replacement.height,
                .byte_size = replacement.byte_size,
                .content_fingerprint = replacement.content_fingerprint,
                .provenance = ArtworkProvenance::embedded,
                .raw_source_path = source.raw_media_path,
                .source_revision = inventory.media_revision,
                .source_ordinal = ordinal,
                .duplicate_of = std::nullopt});
            continue;
        }
        if (adding || (previous_target && ordinal >= *previous_target)) {
            return std::unexpected(
                conflict(source.raw_media_path,
                         "picture edits must use descending original ordinals before additions"));
        }
        previous_target = ordinal;
        if (ordinal >= inventory.items.size() || ordinal >= projected.size() || !change.original ||
            inventory.items[ordinal] != *change.original ||
            inventory.items[ordinal].content_fingerprint != change.expected_target_fingerprint) {
            return std::unexpected(
                conflict(source.raw_media_path, "artwork differs from the reviewed original"));
        }
        if (change.kind == ArtworkWritePlanIntentKind::remove) {
            projected.erase(projected.begin() + static_cast<std::ptrdiff_t>(ordinal));
        } else if (change.kind == ArtworkWritePlanIntentKind::replace && change.replacement) {
            auto& target = projected[ordinal];
            const auto& replacement = *change.replacement;
            target.mime_type = replacement.mime_type;
            target.width = replacement.width;
            target.height = replacement.height;
            target.byte_size = replacement.byte_size;
            target.content_fingerprint = replacement.content_fingerprint;
        } else {
            return std::unexpected(conflict(source.raw_media_path, "invalid artwork change"));
        }
    }
    for (std::size_t index = 0; index < projected.size(); ++index) {
        projected[index].source_ordinal = index;
        projected[index].duplicate_of.reset();
    }
    return projected;
}

core::Result<MetadataWritePlan> merge_artwork_write_plan(MetadataWritePlan metadata,
                                                         ArtworkWritePlan artwork) {
    // Reserve before borrowing paths so even short strings stay put.
    metadata.sources.reserve(metadata.sources.size() + artwork.sources.size());
    std::unordered_map<std::string_view, std::size_t> positions;
    positions.reserve(metadata.sources.capacity());
    for (std::size_t index = 0; index < metadata.sources.size(); ++index) {
        positions.try_emplace(metadata.sources[index].raw_path, index);
    }
    for (auto& source : artwork.sources) {
        if (!source.ready()) {
            for (const auto& issue : source.issues) {
                if (issue.blocking) {
                    return std::unexpected(issue.error);
                }
            }
            return std::unexpected(conflict(source.raw_media_path, "artwork plan is incomplete"));
        }
        const auto found = positions.find(source.raw_media_path);
        if (found == positions.end()) {
            metadata.sources.push_back(MetadataWritePlanSource{
                .raw_path = source.raw_media_path,
                .occurrence_indexes = source.occurrence_indexes,
                .expected_revision = source.expected_media_revision,
                .observed_revision = source.observed_media_revision,
                .adapter_name = std::string{text_adapter_for_artwork(source.adapter_name)},
                .changes = {},
                .issues = {}});
            auto& inserted = metadata.sources.back();
            positions.emplace(inserted.raw_path, metadata.sources.size() - 1U);
            inserted.artwork = std::make_shared<const ArtworkWritePlanSource>(std::move(source));
            continue;
        }
        auto& target = metadata.sources[found->second];
        if (target.expected_revision != source.expected_media_revision ||
            target.observed_revision != source.observed_media_revision) {
            return std::unexpected(conflict(source.raw_media_path,
                                            "tags and artwork have different source revisions"));
        }
        auto& indexes = target.occurrence_indexes;
        std::unordered_set<std::size_t> seen(indexes.begin(), indexes.end());
        for (const auto occurrence : source.occurrence_indexes) {
            if (seen.insert(occurrence).second) {
                indexes.push_back(occurrence);
            }
        }
        target.artwork = std::make_shared<const ArtworkWritePlanSource>(std::move(source));
    }
    return metadata;
}

std::vector<ArtworkWritePlanIntent>
carry_artwork_intents(const std::span<const ArtworkWritePlanIntent> intents,
                      const LocalArtworkInventory& original,
                      const LocalArtworkInventory& converted) {
    const auto embedded = [](const ArtworkInventoryItem& item) {
        return item.provenance == ArtworkProvenance::embedded;
    };
    // The picture the conversion took of the original's, and what it is now.
    const ArtworkInventoryItem* taken = nullptr;
    for (const auto& item : original.items) {
        const auto rank = [](const ArtworkInventoryItem& picture) {
            return std::pair{picture.role != ArtworkRole::front, picture.source_ordinal};
        };
        if (embedded(item) && (taken == nullptr || rank(item) < rank(*taken))) {
            taken = &item;
        }
    }
    const auto found = std::ranges::find_if(converted.items, embedded);
    const auto* made = found == converted.items.end() ? nullptr : &*found;

    std::vector<ArtworkWritePlanIntent> carried;
    carried.reserve(intents.size());
    std::unordered_set<std::size_t> gave_way;
    for (auto intent : intents) {
        intent.raw_media_path = converted.raw_media_path;
        intent.expected_media_revision = converted.media_revision;
        if (intent.kind == ArtworkWritePlanIntentKind::add) {
            // The original had none: the image taken from beside it gives way
            // to the front staged, rather than be a second one.
            if (taken == nullptr && made != nullptr && intent.added_role == ArtworkRole::front &&
                gave_way.insert(intent.occurrence_index).second) {
                carried.push_back(
                    ArtworkWritePlanIntent{.occurrence_index = intent.occurrence_index,
                                           .raw_media_path = intent.raw_media_path,
                                           .expected_media_revision = converted.media_revision,
                                           .target_ordinal = made->source_ordinal,
                                           .expected_target_fingerprint = made->content_fingerprint,
                                           .kind = ArtworkWritePlanIntentKind::remove,
                                           .replacement_raw_path = std::nullopt,
                                           .added_role = ArtworkRole::front,
                                           .added_description = {},
                                           .replacement_donor = std::nullopt});
            }
        } else if (taken != nullptr && made != nullptr &&
                   intent.target_ordinal == taken->source_ordinal) {
            intent.target_ordinal = made->source_ordinal;
            intent.expected_target_fingerprint = made->content_fingerprint;
        } else if (intent.kind == ArtworkWritePlanIntentKind::remove) {
            continue;
        } else {
            const auto target = std::ranges::find_if(original.items, [&](const auto& item) {
                return embedded(item) && item.source_ordinal == intent.target_ordinal;
            });
            if (target != original.items.end()) {
                intent.added_role = target->role;
                intent.added_description = target->description;
            }
            intent.kind = ArtworkWritePlanIntentKind::add;
            intent.target_ordinal = 0U;
            intent.expected_target_fingerprint = {};
        }
        carried.push_back(std::move(intent));
    }
    return carried;
}
} // namespace trackknife::metadata
