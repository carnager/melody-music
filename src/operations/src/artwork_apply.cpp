// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/operations/artwork_apply.hpp"

#include "trackknife/core/local_sources.hpp"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <filesystem>
#include <map>
#include <ranges>
#include <string>
#include <sys/stat.h>
#include <utility>
#include <vector>

namespace trackknife::operations {
namespace {

[[nodiscard]] core::Error apply_error(const core::ErrorCode code, std::string message,
                                      const std::string& raw_path = {}) {
    core::Error result{.code = code, .message = std::move(message), .context = {}};
    if (!raw_path.empty()) {
        result.context.push_back({.key = "source", .value = core::escape_raw_path(raw_path)});
    }
    return result;
}

// What is written is a JPEG within the edge -- converted when it is
// larger, or no JPEG. Unknown dimensions go to the fitter, which decodes and
// knows.
[[nodiscard]] bool needs_fitting(const metadata::ArtworkImageFile& image,
                                 const std::uint32_t edge) {
    return image.mime_type != "image/jpeg" ||
           (edge != 0U &&
            (!image.width || !image.height || std::max(*image.width, *image.height) > edge));
}

// An existing picture is identified by its original ordinal. An added front
// has one folder destination per track. Distinct originals can have identical
// thumbnails, so the embedded bytes cannot identify the folder copy.
using Picture = std::pair<std::string_view, std::optional<std::size_t>>;
using FolderImages = std::map<Picture, metadata::ArtworkImageFile>;

// Points every replacement over a size limit at a converted copy, before the
// plan inspects it. Converting here rather than after planning is what lets a
// cover over the replacement byte limit through: shrinking it is the point.
[[nodiscard]] core::Result<FolderImages>
fit_covers(std::vector<metadata::ArtworkWritePlanIntent>& intents,
           const metadata::ArtworkStoragePolicy& policy,
           const core::CancellationToken& cancellation, const ArtworkImageFitter& fitter,
           const ArtworkFileAccess& access) {
    FolderImages folders;
    const auto embed_edge = policy.embed ? policy.max_embedded_edge : 0U;
    const auto folder_edge = policy.write_folder_image ? policy.max_folder_edge : 0U;
    // Without a converter -- a caller that never resizes -- covers go as
    // they are, unless a size limit asks for one.
    if (!fitter && embed_edge == 0U && folder_edge == 0U)
        return folders;
    if (!fitter)
        return std::unexpected(apply_error(core::ErrorCode::invalid_argument,
                                           "Cover size limits need an image converter"));
    // One conversion per distinct input, however many files it goes into.
    struct Conversion {
        metadata::ArtworkImageFile original;
        metadata::ArtworkImageFile carried;
        std::optional<metadata::ArtworkImageFile> folder;
    };
    using Input = std::pair<std::string, std::optional<std::size_t>>;
    std::map<Input, Conversion> conversions;
    for (auto& intent : intents) {
        if ((intent.kind != metadata::ArtworkWritePlanIntentKind::add &&
             intent.kind != metadata::ArtworkWritePlanIntentKind::replace) ||
            (!intent.replacement_raw_path && !intent.replacement_donor))
            continue;
        const auto& donor = intent.replacement_donor;
        const auto key = donor ? Input{donor->raw_path, donor->embedded_source_ordinal}
                               : Input{*intent.replacement_raw_path, std::nullopt};
        auto found = conversions.find(key);
        if (found == conversions.end()) {
            if (cancellation.is_cancellation_requested())
                return std::unexpected(
                    apply_error(core::ErrorCode::cancelled, "Cover review cancelled"));
            core::Result<metadata::ArtworkImageFile> source =
                donor ? core::Result<metadata::ArtworkImageFile>{*donor}
                      : access.image_file(*intent.replacement_raw_path,
                                          maximum_fittable_artwork_bytes, cancellation);
            if (!source)
                return std::unexpected(source.error());
            const auto fit =
                [&](const std::uint32_t edge) -> core::Result<metadata::ArtworkImageFile> {
                if (!needs_fitting(*source, edge))
                    return *source;
                return fitter(*source, edge, cancellation);
            };
            auto carried = fit(policy.embed ? embed_edge : folder_edge);
            if (!carried)
                return std::unexpected(carried.error());
            std::optional<metadata::ArtworkImageFile> folder;
            if (policy.embed && policy.write_folder_image && embed_edge != folder_edge) {
                auto image = fit(folder_edge);
                if (!image)
                    return std::unexpected(image.error());
                folder = std::move(*image);
            }
            found = conversions
                        .emplace(key, Conversion{std::move(*source), std::move(*carried),
                                                 std::move(folder)})
                        .first;
        }
        const auto& conversion = found->second;
        if (donor && *donor != conversion.original)
            return std::unexpected(apply_error(core::ErrorCode::conflict,
                                               "Cover reviews disagree on the donor image",
                                               intent.raw_media_path));
        const auto add = intent.kind == metadata::ArtworkWritePlanIntentKind::add;
        if (conversion.folder && (!add || intent.added_role == metadata::ArtworkRole::front)) {
            const Picture target{intent.raw_media_path,
                                 add ? std::nullopt : std::optional{intent.target_ordinal}};
            auto [position, inserted] = folders.try_emplace(target, *conversion.folder);
            if (!inserted &&
                position->second.content_fingerprint != conversion.folder->content_fingerprint)
                return std::unexpected(apply_error(core::ErrorCode::conflict,
                                                   "Different front images target one source",
                                                   intent.raw_media_path));
        }
        if (conversion.carried.content_fingerprint != conversion.original.content_fingerprint) {
            intent.replacement_raw_path = conversion.carried.raw_path;
            intent.replacement_donor.reset();
        }
    }
    return folders;
}

} // namespace

ArtworkFileAccess local_artwork_file_access() {
    return ArtworkFileAccess{
        .inventory = metadata::read_local_artwork_inventory,
        .image_file = metadata::read_artwork_image_file,
        .image_bytes = metadata::read_artwork_image_bytes,
        .revision = core::observe_local_source_revision,
        .destination = [](const std::string& destination, const core::CancellationToken& token)
            -> core::Result<std::optional<metadata::ArtworkImageFile>> {
            struct stat status{};
            if (::lstat(destination.c_str(), &status) == 0) {
                if (!S_ISREG(status.st_mode) || status.st_nlink != 1)
                    return std::unexpected(apply_error(
                        core::ErrorCode::conflict,
                        "Folder image must be a regular file with one link", destination));
                auto original = metadata::read_artwork_image_file(
                    destination, metadata::maximum_replacement_bytes, token);
                if (!original)
                    return std::unexpected(original.error());
                return std::optional{std::move(*original)};
            }
            if (errno != ENOENT) {
                return std::unexpected(
                    apply_error(core::ErrorCode::io, "Cannot inspect folder image", destination));
            }
            return std::optional<metadata::ArtworkImageFile>{};
        }};
}

core::Result<metadata::ArtworkWritePlan>
plan_artwork_storage(std::vector<metadata::ArtworkWritePlanIntent> intents,
                     const metadata::ArtworkStoragePolicy& policy,
                     const core::CancellationToken& cancellation, const ArtworkImageFitter& fitter,
                     const ArtworkFileAccess& access) {
    if (intents.empty() || intents.size() > 100'000U)
        return std::unexpected(apply_error(core::ErrorCode::invalid_argument,
                                           "Cover review requires 1–100000 intents"));
    const auto& name = policy.folder_image_name;
    if ((!policy.embed && !policy.write_folder_image) ||
        !metadata::known_artwork_fetch_source(policy.fetch_source) ||
        (policy.write_folder_image && (name.empty() || name == "." || name == ".." ||
                                       name.find_first_of("/\\") != std::string::npos ||
                                       name.find('\0') != std::string::npos))) {
        return std::unexpected(apply_error(
            core::ErrorCode::invalid_argument,
            "Choose embedding and/or a folder image with a plain filename in Cover settings"));
    }
    auto fitted = fit_covers(intents, policy, cancellation, fitter, access);
    if (!fitted)
        return std::unexpected(fitted.error());
    core::Result<metadata::ArtworkWritePlan> plan = metadata::ArtworkWritePlan{};
    if (policy.embed) {
        plan = metadata::build_artwork_write_plan(
            intents,
            [&access](const std::string& raw_path, const core::CancellationToken& token) {
                auto inventory_policy = metadata::default_artwork_inventory_policy();
                inventory_policy.external_patterns.clear();
                return access.inventory(raw_path, inventory_policy, token);
            },
            [&access](const std::string& raw_path, const core::CancellationToken& token) {
                return access.image_file(raw_path, metadata::maximum_replacement_bytes, token);
            },
            cancellation);
        if (!plan || !plan->ready())
            return plan;
    } else {
        // Folder-only publication does not require an embedded writer. Build
        // revision-qualified front-image inputs without implying tag capability.
        plan->logical_intent_count = intents.size();
        std::map<std::string_view, std::size_t> positions;
        std::map<Picture, metadata::ArtworkImageFile> inputs;
        for (const auto& intent : intents) {
            if (cancellation.is_cancellation_requested())
                return std::unexpected(
                    apply_error(core::ErrorCode::cancelled, "Cover review cancelled"));
            if (intent.kind == metadata::ArtworkWritePlanIntentKind::remove)
                continue;
            auto role = intent.added_role;
            if (intent.kind == metadata::ArtworkWritePlanIntentKind::replace) {
                auto inventory =
                    access.inventory(intent.raw_media_path,
                                     metadata::default_artwork_inventory_policy(), cancellation);
                if (!inventory)
                    return std::unexpected(inventory.error());
                const auto target = std::ranges::find_if(inventory->items, [&](const auto& item) {
                    return item.provenance == metadata::ArtworkProvenance::embedded &&
                           item.source_ordinal == intent.target_ordinal;
                });
                if (target == inventory->items.end() ||
                    target->content_fingerprint != intent.expected_target_fingerprint)
                    return std::unexpected(apply_error(core::ErrorCode::conflict,
                                                       "Reviewed front cover changed",
                                                       intent.raw_media_path));
                role = target->role;
            }
            if ((intent.kind != metadata::ArtworkWritePlanIntentKind::add &&
                 intent.kind != metadata::ArtworkWritePlanIntentKind::replace) ||
                role != metadata::ArtworkRole::front ||
                (!intent.replacement_raw_path && !intent.replacement_donor))
                return std::unexpected(apply_error(core::ErrorCode::unsupported,
                                                   "Folder-only mode accepts front images; enable "
                                                   "embedding for other artwork roles"));
            auto observed = access.revision(intent.raw_media_path);
            if (!observed || !intent.expected_media_revision ||
                *observed != *intent.expected_media_revision)
                return std::unexpected(apply_error(core::ErrorCode::conflict,
                                                   "Cover source changed after inspection",
                                                   intent.raw_media_path));
            const auto& donor = intent.replacement_donor;
            const Picture input = donor ? Picture{donor->raw_path, donor->embedded_source_ordinal}
                                        : Picture{*intent.replacement_raw_path, std::nullopt};
            auto [entry, first] = inputs.try_emplace(input);
            auto& image = entry->second;
            if (first && donor) {
                auto verified =
                    access.image_bytes(*donor, metadata::maximum_replacement_bytes, cancellation);
                if (!verified)
                    return std::unexpected(verified.error());
                image = *donor;
            } else if (first) {
                auto read = access.image_file(*intent.replacement_raw_path,
                                              metadata::maximum_replacement_bytes, cancellation);
                if (!read)
                    return std::unexpected(read.error());
                image = std::move(*read);
            } else if (donor && *donor != image) {
                return std::unexpected(apply_error(core::ErrorCode::conflict,
                                                   "Cover reviews disagree on the donor image",
                                                   intent.raw_media_path));
            }
            const auto [position, inserted] =
                positions.try_emplace(intent.raw_media_path, plan->sources.size());
            if (!inserted) {
                auto& found = plan->sources[position->second];
                if (found.change.replacement->content_fingerprint != image.content_fingerprint)
                    return std::unexpected(apply_error(core::ErrorCode::conflict,
                                                       "Different front images target one source",
                                                       intent.raw_media_path));
                if (!std::ranges::contains(found.occurrence_indexes, intent.occurrence_index))
                    found.occurrence_indexes.push_back(intent.occurrence_index);
                continue;
            }
            plan->sources.push_back({.raw_media_path = intent.raw_media_path,
                                     .occurrence_indexes = {intent.occurrence_index},
                                     .expected_media_revision = intent.expected_media_revision,
                                     .observed_media_revision = *observed,
                                     .adapter_name = "folder-image-v1",
                                     .change = {.kind = metadata::ArtworkWritePlanIntentKind::add,
                                                .target_ordinal = 0,
                                                .expected_target_fingerprint = {},
                                                .original = std::nullopt,
                                                .replacement = image,
                                                .added_role = metadata::ArtworkRole::front,
                                                .added_description = {}},
                                     .issues = {},
                                     .additional_changes = {},
                                     .embed = false,
                                     .folder_image = std::nullopt});
        }
        if (plan->sources.empty())
            return std::unexpected(apply_error(
                core::ErrorCode::invalid_argument,
                "Folder-image deletion is not supported; select a front image to publish"));
    }
    if (!policy.write_folder_image)
        return plan;
    struct Destination {
        core::ContentFingerprint fingerprint;
        std::optional<metadata::ArtworkImageFile> original;
    };
    std::map<std::string, Destination> destinations;
    for (auto& source : plan->sources) {
        if (cancellation.is_cancellation_requested())
            return std::unexpected(
                apply_error(core::ErrorCode::cancelled, "Cover review cancelled"));
        for (const auto& change : metadata::artwork_changes(source)) {
            const auto role = change.original ? change.original->role : change.added_role;
            if (!change.replacement || role != metadata::ArtworkRole::front)
                continue;
            const Picture target{source.raw_media_path, change.original
                                                            ? std::optional{change.target_ordinal}
                                                            : std::nullopt};
            const auto converted = fitted->find(target);
            const auto& image =
                converted == fitted->end() ? *change.replacement : converted->second;
            auto filename = std::filesystem::path{name};
            filename.replace_extension(image.mime_type == "image/png" ? ".png" : ".jpg");
            const auto destination =
                (std::filesystem::path{source.raw_media_path}.parent_path() / filename).native();
            const auto [found, inserted] = destinations.try_emplace(destination);
            auto& folder = found->second;
            if (inserted) {
                auto existing = access.destination(destination, cancellation);
                if (!existing)
                    return std::unexpected(existing.error());
                folder = {.fingerprint = image.content_fingerprint,
                          .original = std::move(*existing)};
            } else if (folder.fingerprint != image.content_fingerprint) {
                return std::unexpected(apply_error(
                    core::ErrorCode::conflict,
                    "Different front covers target the same folder image", destination));
            }
            source.folder_image = metadata::FolderImageWritePlan{
                .raw_path = destination, .image = image, .original = folder.original};
        }
        if (!source.embed && !source.folder_image)
            return std::unexpected(apply_error(core::ErrorCode::invalid_argument,
                                               "Folder-only storage requires a front cover; enable "
                                               "embedding for other roles or removal",
                                               source.raw_media_path));
    }
    return plan;
}

std::size_t ArtworkApplyResult::committed_source_count() const noexcept {
    return static_cast<std::size_t>(std::ranges::count(sources, MetadataApplySourceState::committed,
                                                       &MetadataApplySourceResult::state));
}

std::size_t ArtworkApplyResult::failed_source_count() const noexcept {
    return static_cast<std::size_t>(std::ranges::count(sources, MetadataApplySourceState::failed,
                                                       &MetadataApplySourceResult::state));
}

std::size_t ArtworkApplyResult::cancelled_source_count() const noexcept {
    return static_cast<std::size_t>(std::ranges::count(sources, MetadataApplySourceState::cancelled,
                                                       &MetadataApplySourceResult::state));
}

} // namespace trackknife::operations
