// SPDX-License-Identifier: GPL-3.0-only
#include "workspace/preparation_planning.hpp"

#include "bench/metadata_dialog_helpers.hpp"
#include "bench/settings_keys.hpp"
#include "trackknife/metadata/draft_document.hpp"
#include "trackknife/operations/output_path_preflight.hpp"

#include <QSettings>

#include <algorithm>
#include <filesystem>
#include <map>
#include <numeric>
#include <set>
#include <string>
#include <utility>

namespace trackknife::bench {
namespace {

[[nodiscard]] std::optional<std::string> valueOf(const std::map<std::string, std::string>& values,
                                                 const std::string& key) {
    const auto found = values.find(key);
    return found == values.end() ? std::nullopt : std::optional{found->second};
}

struct Placement {
    operations::DestinationProfile destination;
    // Each file's folder below it.
    std::map<std::string, std::string> relative;
};

// A move of every file to the folder it belongs in: its original's for one
// converted, else the one it is in.
[[nodiscard]] core::Result<Placement>
placeAtHome(const metadata::StagedMetadataSelection& selection,
            const std::map<std::string, std::string>& homes) {
    std::map<std::string, std::filesystem::path> folders;
    std::filesystem::path root;
    for (std::size_t item = 0U; item < selection.item_count(); ++item) {
        const auto& path = selection.source(item).raw_path;
        const std::filesystem::path home{
            valueOf(homes, path).value_or(std::filesystem::path{path}.parent_path().native())};
        folders.emplace(path, home);
        if (root.empty()) {
            root = home;
            continue;
        }
        const auto [end, unused] =
            std::mismatch(root.begin(), root.end(), home.begin(), home.end());
        std::filesystem::path common;
        for (auto part = root.begin(); part != end; ++part) {
            common /= *part;
        }
        root = std::move(common);
    }
    if (root == root.root_path()) {
        return core::fail(core::ErrorCode::invalid_argument,
                          "the originals share no folder; convert those of one folder at a time");
    }
    Placement placed{.destination = folderDestination(root.native()), .relative = {}};
    for (const auto& [path, home] : folders) {
        const auto below = home.lexically_relative(root);
        placed.relative.emplace(path, below == "." ? std::string{} : below.native());
    }
    return placed;
}

} // namespace

core::Result<operations::PreparationPlan>
planPreparation(PreparationRequest request, const core::CancellationToken& cancellation) {
    auto operation_selection = request.operations;
    // Files converted go beside their originals unless they are moved elsewhere.
    std::map<std::string, std::string> places;
    if (!request.homes.empty() && !operation_selection.move_files) {
        auto placed = placeAtHome(*request.selection, request.homes);
        if (!placed) {
            return std::unexpected(std::move(placed.error()));
        }
        operation_selection.move_files = true;
        request.destination = std::move(placed->destination);
        places = std::move(placed->relative);
        if (!request.layout) {
            // Neither renamed nor moved, it keeps its name.
            request.layout =
                operations::OutputLayoutProfile{.schema_version = 1U,
                                                .name = "in place",
                                                .dialect = {},
                                                .relative_directory_expression = {},
                                                .basename_expression = "$info(filename)",
                                                .sanitization_policy = {"linux", 1U}};
        }
    }
    const auto& tools = request.tools;
    const auto& draft = request.draft;
    // Automatic scripts already staged their edits into the draft.
    const auto metadata_context_change_count =
        (operation_selection.save_tags ? draft.patch_count() : 0U) + request.artwork.size();
    std::optional<metadata::MetadataWritePlan> metadata_plan;
    if (operation_selection.save_tags && !draft.empty()) {
        auto revalidated = metadata::build_metadata_write_plan(
            *request.selection, draft, tools.access, cancellation, request.options);
        if (!revalidated) {
            return std::unexpected(std::move(revalidated.error()));
        }
        metadata_plan = std::move(*revalidated);
    }

    if (!request.artwork.empty()) {
        // Images of this computer handed over first when the
        // engine writes; planned against the files where they are.
        auto staged = stageReplacements(std::move(request.artwork), tools, cancellation,
                                        request.cover_policy);
        if (!staged) {
            return std::unexpected(staged.error());
        }
        auto art =
            operations::plan_artwork_storage(std::move(*staged), request.cover_policy, cancellation,
                                             artworkFitterFor(tools), tools.artwork);
        if (!art) {
            return std::unexpected(art.error());
        }
        auto merged = metadata::merge_artwork_write_plan(
            std::move(metadata_plan).value_or(metadata::MetadataWritePlan{}), std::move(*art));
        if (!merged) {
            return std::unexpected(merged.error());
        }
        metadata_plan = std::move(*merged);
    }
    std::optional<operations::OutputPathPlan> path_plan;
    std::optional<operations::OutputPathPreflight> path_preflight;
    if (operation_selection.rename_files || operation_selection.move_files) {
        const auto& naming_selection = *request.selection;
        std::vector<std::size_t> items(naming_selection.item_count());
        std::iota(items.begin(), items.end(), std::size_t{0});
        auto documents =
            metadata::materialize_metadata_draft(naming_selection, draft, items, cancellation);
        if (!documents) {
            return std::unexpected(std::move(documents.error()));
        }
        std::vector<operations::OutputPathPlanningItem> planning_items;
        planning_items.reserve(items.size());
        for (const auto item_index : items) {
            const auto& source = naming_selection.source(item_index);
            if (!source.source_revision) {
                return core::fail(core::ErrorCode::conflict,
                                  "File path planning requires a fresh source revision "
                                  "for every selected track",
                                  {{.key = "item", .value = std::to_string(item_index)}});
            }
            planning_items.push_back(operations::OutputPathPlanningItem{
                .item_index = item_index,
                .source_raw_path = source.raw_path,
                .source_revision = *source.source_revision,
                .final_metadata = std::move((*documents)[item_index]),
                .home_raw_path = valueOf(request.homes, source.raw_path),
                .relative_directory = valueOf(places, source.raw_path),
            });
        }
        auto planned = operations::plan_output_paths(
            planning_items,
            operations::OutputPathOperationSelection{
                .rename_files = operation_selection.rename_files,
                .move_files = operation_selection.move_files,
            },
            std::move(*request.layout), std::move(request.destination), {}, cancellation);
        if (!planned) {
            return std::unexpected(std::move(planned.error()));
        }
        path_plan = std::move(*planned);
        path_plan->folder_top = std::move(request.folder_top);
        if (path_plan->ready()) {
            auto checked =
                tools.preflight
                    ? tools.preflight(*path_plan, cancellation)
                    : operations::preflight_output_paths_with_companions(*path_plan, cancellation);
            if (!checked) {
                return std::unexpected(std::move(checked.error()));
            }
            // The plan as checked -- with the files travelling
            // along with the album.
            path_plan = checked->plan;
            path_preflight = std::move(*checked);
        }
    }
    // The folder cover of files that all move to one other folder
    // is written there, once they -- and what travels with them -- are.
    if (metadata_plan && path_preflight) {
        std::map<std::string, std::set<std::string>> leaving;
        for (const auto& source : path_preflight->sources) {
            if (source.planned.companion) {
                continue;
            }
            const std::filesystem::path from{source.planned.source_raw_path};
            leaving[from.parent_path().native()].insert(
                source.planned.no_change
                    ? from.parent_path().native()
                    : std::filesystem::path{source.planned.target_raw_path}.parent_path().native());
        }
        for (auto& source : metadata_plan->sources) {
            if (!source.artwork || !source.artwork->folder_image) {
                continue;
            }
            const std::filesystem::path image{source.artwork->folder_image->raw_path};
            const auto found = leaving.find(image.parent_path().native());
            if (found == leaving.end() || found->second.size() != 1U ||
                *found->second.begin() == image.parent_path().native()) {
                continue;
            }
            auto artwork = std::make_shared<metadata::ArtworkWritePlanSource>(*source.artwork);
            artwork->folder_image->raw_path =
                (std::filesystem::path{*found->second.begin()} / image.filename()).native();
            if (!artwork->folder_image->original) {
                auto there =
                    tools.artwork.destination(artwork->folder_image->raw_path, cancellation);
                if (!there) {
                    return std::unexpected(std::move(there.error()));
                }
                artwork->folder_image->original = std::move(*there);
            }
            source.artwork = std::move(artwork);
        }
    }
    return operations::assemble_preparation_plan(operation_selection, metadata_context_change_count,
                                                 std::move(metadata_plan), std::move(path_plan),
                                                 std::move(path_preflight));
}

namespace {

// The review only needs display text. Keep the actual images in the
// reviewed plan and preserve the first occurrence of each raw path.
struct CoverReview {
    std::set<std::string> paths;
    std::vector<QStringList> rows;

    void add(const metadata::FolderImageWritePlan& image) {
        if (!paths.insert(image.raw_path).second)
            return;
        const bool identical = image.original && image.original->content_fingerprint ==
                                                     image.image.content_fingerprint;
        rows.push_back({display_raw_path(image.raw_path),
                        identical        ? QStringLiteral("Already matches")
                        : image.original ? QStringLiteral("Replace (retain backup)")
                                         : QStringLiteral("Create"),
                        display_raw_path(image.image.raw_path)});
    }

    bool movingAway(const operations::OutputPathPreflight& paths_to_write) const {
        if (paths.empty())
            return false;
        std::set<std::filesystem::path> folders;
        for (const auto& path : paths)
            folders.insert(std::filesystem::path{path}.parent_path());
        return std::ranges::any_of(paths_to_write.sources, [&](const auto& source) {
            return source.publication != operations::OutputPathPublicationKind::no_change &&
                   folders.contains(
                       std::filesystem::path{source.planned.source_raw_path}.parent_path());
        });
    }
};

} // namespace

std::vector<QStringList> folderImageReviewRows(const metadata::ArtworkWritePlan& plan) {
    CoverReview review;
    for (const auto& source : plan.sources) {
        if (source.folder_image)
            review.add(*source.folder_image);
    }
    return std::move(review.rows);
}

PreparationReview reviewPreparation(operations::PreparationPlan plan) {
    PreparationReview review;
    if (plan.ready()) {
        CoverReview covers;
        if (plan.metadata) {
            for (const auto& source : plan.metadata->sources) {
                if (source.artwork && source.artwork->folder_image)
                    covers.add(*source.artwork->folder_image);
            }
        }
        // A cover that follows its album already names the new folder.
        // Never leave one behind when its files move away.
        if (plan.path_preflight && covers.movingAway(*plan.path_preflight)) {
            review.moving_from_cover_folder = true;
            return review;
        }
        review.covers = std::move(covers.rows);
        review.plan = std::make_shared<const operations::PreparationPlan>(std::move(plan));
        return review;
    }

    const auto report = [&](const std::string& path, const QString& detail) {
        review.problems.push_back(
            {path.empty() ? QStringLiteral("Selection") : display_raw_path(path), detail});
    };
    for (const auto& issue : plan.issues) {
        if (issue.blocking)
            report({}, display_utf8(issue.message));
    }
    std::size_t changes = 0;
    if (plan.metadata) {
        const auto check = [&](const auto& entry, const std::string& path, bool media) {
            for (const auto& issue : entry.issues) {
                if (!issue.blocking)
                    continue;
                if (media && issue.kind == metadata::MetadataWritePlanIssueKind::source_changed) {
                    ++changes;
                    review.changed.emplace(path, path);
                }
                report(path,
                       QStringLiteral("%1: %2").arg(
                           display_utf8(metadata::metadata_write_plan_issue_kind_name(issue.kind)),
                           display_utf8(issue.error.message)));
            }
        };
        for (const auto& source : plan.metadata->sources)
            check(source, source.raw_path, true);
        for (const auto& sheet : plan.metadata->cue_sheets)
            check(sheet, sheet.raw_cue_path, false);
        for (const auto& sidecar : plan.metadata->sidecars)
            check(sidecar, sidecar.raw_audio_path, false);
    }
    if (plan.output_paths) {
        for (const auto& issue : plan.output_paths->issues) {
            if (issue.blocking)
                report(issue.source_raw_path.value_or(std::string{}),
                       QStringLiteral("%1: %2").arg(
                           display_utf8(operations::output_path_plan_issue_kind_name(issue.kind)),
                           display_utf8(issue.message)));
        }
    }
    if (plan.path_preflight) {
        for (const auto& issue : plan.path_preflight->issues) {
            if (issue.blocking)
                report(
                    issue.source_raw_path,
                    QStringLiteral("%1: %2").arg(
                        display_utf8(operations::output_path_preflight_issue_kind_name(issue.kind)),
                        display_utf8(issue.message)));
        }
    }
    // Count issues separately from paths: one file can have several.
    if (changes != review.problems.size())
        review.changed.clear();
    return review;
}

operations::DestinationProfile folderDestination(std::string root_raw_path) {
    return operations::DestinationProfile{
        .schema_version = 1U,
        .name = "Folder",
        .root_raw_path = std::move(root_raw_path),
        .containment_policy = {"lexical-beneath-root", 1U},
    };
}

metadata::MetadataWritePlanOptions writePlanOptions() {
    const QSettings stored;
    return metadata::MetadataWritePlanOptions{
        .sidecar_loudness =
            stored.value(QLatin1String(SettingsKeys::replaygain_sidecar_only_key), false).toBool(),
        .true_peak_loudness =
            stored.value(QLatin1String(SettingsKeys::replaygain_true_peak_key), false).toBool()};
}

} // namespace trackknife::bench
