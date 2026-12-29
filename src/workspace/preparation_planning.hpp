// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "bench/file_work_tools.hpp"
#include "bench/preparation_feedback.hpp"
#include "trackknife/core/cancellation.hpp"
#include "trackknife/core/result.hpp"
#include "trackknife/metadata/artwork_write_plan.hpp"
#include "trackknife/metadata/staged_patch.hpp"
#include "trackknife/metadata/write_plan.hpp"
#include "trackknife/operations/output_path_plan.hpp"
#include "trackknife/operations/preparation_plan.hpp"

#include <QStringList>

#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace trackknife::bench {

// What one Apply writes, as the tagger asks it: the
// draft over the files read, which of them, and what is done to them.
struct PreparationRequest {
    std::shared_ptr<const metadata::StagedMetadataSelection> selection;
    // WYSIWYG: exactly what is staged. Empty when tags are not saved.
    metadata::StagedMetadataPatchSet draft;
    operations::PreparationOperationSelection operations;
    std::optional<operations::OutputLayoutProfile> layout;
    std::optional<operations::DestinationProfile> destination;
    metadata::MetadataWritePlanOptions options;
    std::vector<metadata::ArtworkWritePlanIntent> artwork;
    metadata::ArtworkStoragePolicy cover_policy;
    FileWorkTools tools;
    // The folder of the original of each file converted and not yet in place.
    // It goes there unless it is moved.
    std::map<std::string, std::string> homes{};
    // How far up the folders left empty go, where it was chosen.
    std::optional<operations::FolderTopChoice> folder_top{};
};

// A ready plan can require cover confirmation. A blocked one lists
// every problem and which files can be reread when that alone would help.
struct PreparationReview {
    std::shared_ptr<const operations::PreparationPlan> plan;
    std::vector<QStringList> covers;
    bool moving_from_cover_folder{false};
    std::map<std::string, std::string> changed;
    std::vector<PreparationFeedbackRow> problems;
};

[[nodiscard]] PreparationReview reviewPreparation(operations::PreparationPlan plan);
[[nodiscard]] std::vector<QStringList>
folderImageReviewRows(const metadata::ArtworkWritePlan& plan);

// The plan, every file checked against what it is now. Run on a worker.
[[nodiscard]] core::Result<operations::PreparationPlan>
planPreparation(PreparationRequest request, const core::CancellationToken& cancellation);

// A folder moved into, as a destination.
[[nodiscard]] operations::DestinationProfile folderDestination(std::string root_raw_path);

// How a plan treats loudness, as Settings say.
[[nodiscard]] metadata::MetadataWritePlanOptions writePlanOptions();

} // namespace trackknife::bench
