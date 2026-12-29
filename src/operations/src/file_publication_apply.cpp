// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/operations/file_publication_apply.hpp"
#include "trackknife/metadata/artwork.hpp"

#include "trackknife/core/local_sources.hpp"
#include "trackknife/metadata/flac_writer.hpp"
#include "trackknife/metadata/mp3_writer.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <ranges>
#include <set>
#include <span>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace trackknife::operations {
namespace {

constexpr std::size_t maximum_apply_parallelism = 8U;

[[nodiscard]] core::Error apply_error(const core::ErrorCode code, std::string message,
                                      const std::string& source_raw_path = {},
                                      const std::string& target_raw_path = {}) {
    core::Error result{.code = code, .message = std::move(message), .context = {}};
    if (!source_raw_path.empty()) {
        result.context.push_back(
            {.key = "source", .value = core::escape_raw_path(source_raw_path)});
    }
    if (!target_raw_path.empty()) {
        result.context.push_back(
            {.key = "target", .value = core::escape_raw_path(target_raw_path)});
    }
    return result;
}

class SynchronizedJournal final : public FilePublicationJournal {
  public:
    explicit SynchronizedJournal(FilePublicationJournal& journal) : journal_{journal} {}

    [[nodiscard]] core::Result<void> create(const FilePublicationJournalRecord& record) override {
        std::scoped_lock lock{mutex_};
        return journal_.create(record);
    }

    [[nodiscard]] core::Result<void>
    transition(const core::StableId& id,
               const FilePublicationJournalTransition& transition) override {
        std::scoped_lock lock{mutex_};
        return journal_.transition(id, transition);
    }

    [[nodiscard]] core::Result<std::optional<FilePublicationJournalRecord>>
    load(const core::StableId& id) const override {
        std::scoped_lock lock{mutex_};
        return journal_.load(id);
    }

    [[nodiscard]] core::Result<std::vector<FilePublicationJournalRecord>>
    load_incomplete() const override {
        std::scoped_lock lock{mutex_};
        return journal_.load_incomplete();
    }

    [[nodiscard]] core::Result<std::vector<FilePublicationJournalRecord>>
    load_reversals(const core::StableId& journal_id) const override {
        std::scoped_lock lock{mutex_};
        return journal_.load_reversals(journal_id);
    }

    [[nodiscard]] core::Result<std::optional<FilePublicationBackupRecord>>
    load_backup(const core::StableId& id) const override {
        std::scoped_lock lock{mutex_};
        return journal_.load_backup(id);
    }

    [[nodiscard]] core::Result<std::vector<FilePublicationBackupRecord>>
    load_backups() const override {
        std::scoped_lock lock{mutex_};
        return journal_.load_backups();
    }

    [[nodiscard]] core::Result<void>
    transition_backup(const core::StableId& id,
                      const FilePublicationBackupTransition& transition) override {
        std::scoped_lock lock{mutex_};
        return journal_.transition_backup(id, transition);
    }

  private:
    FilePublicationJournal& journal_;
    mutable std::mutex mutex_;
};

class SynchronizedMetadataJournal final : public MetadataOperationJournal {
  public:
    explicit SynchronizedMetadataJournal(MetadataOperationJournal& journal) : journal_{journal} {}

    [[nodiscard]] core::Result<void> create(const MetadataOperationJournalRecord& record) override {
        std::scoped_lock lock{mutex_};
        return journal_.create(record);
    }

    [[nodiscard]] core::Result<void>
    transition(const core::StableId& id,
               const MetadataOperationJournalTransition& transition) override {
        std::scoped_lock lock{mutex_};
        return journal_.transition(id, transition);
    }

    [[nodiscard]] core::Result<std::optional<MetadataOperationJournalRecord>>
    load(const core::StableId& id) const override {
        std::scoped_lock lock{mutex_};
        return journal_.load(id);
    }

    [[nodiscard]] core::Result<std::vector<MetadataOperationJournalRecord>>
    load_incomplete() const override {
        std::scoped_lock lock{mutex_};
        return journal_.load_incomplete();
    }

    [[nodiscard]] core::Result<std::optional<MetadataOperationBackupRecord>>
    load_backup(const core::StableId& id) const override {
        std::scoped_lock lock{mutex_};
        return journal_.load_backup(id);
    }

    [[nodiscard]] core::Result<std::vector<MetadataOperationBackupRecord>>
    load_backups() const override {
        std::scoped_lock lock{mutex_};
        return journal_.load_backups();
    }

    [[nodiscard]] core::Result<void>
    transition_backup(const core::StableId& id,
                      const MetadataOperationBackupTransition& transition) override {
        std::scoped_lock lock{mutex_};
        return journal_.transition_backup(id, transition);
    }

  private:
    MetadataOperationJournal& journal_;
    mutable std::mutex mutex_;
};

struct DirectoryTopologyGroup {
    std::mutex mutex;
    std::unordered_set<std::string> created_raw_paths;
};

[[nodiscard]] core::Result<void>
require_reviewed_topology(const OutputPathPreflightSource& reviewed,
                          const OutputPathPreflightSource& refreshed,
                          const DirectoryTopologyGroup* group) {
    if (refreshed.publication != reviewed.publication ||
        refreshed.target_filesystem_device != reviewed.target_filesystem_device) {
        return std::unexpected(
            apply_error(core::ErrorCode::conflict,
                        "Filesystem publication kind changed after the reviewed preflight",
                        reviewed.planned.source_raw_path, reviewed.planned.target_raw_path));
    }
    const auto& expected = reviewed.missing_directory_raw_paths;
    const auto& current = refreshed.missing_directory_raw_paths;
    if (current.size() > expected.size() ||
        !std::ranges::equal(current, std::span{expected}.last(current.size()))) {
        return std::unexpected(
            apply_error(core::ErrorCode::conflict,
                        "Target directory topology changed after the reviewed preflight",
                        reviewed.planned.source_raw_path, reviewed.planned.target_raw_path));
    }
    const auto appeared_count = expected.size() - current.size();
    for (std::size_t index = 0U; index < appeared_count; ++index) {
        if (group == nullptr || !group->created_raw_paths.contains(expected[index])) {
            return std::unexpected(apply_error(
                core::ErrorCode::conflict,
                "A reviewed missing target directory appeared outside this publication batch",
                reviewed.planned.source_raw_path, reviewed.planned.target_raw_path));
        }
    }
    return {};
}

[[nodiscard]] core::Result<OutputPathPreflight>
refresh_source_preflight(const OutputPathPreflight& reviewed, const std::size_t source_index,
                         const core::CancellationToken& cancellation) {
    // Keep the reviewed policy and issues, but copy only this file.
    const OutputPathPlan source_plan{
        .layout = reviewed.plan.layout,
        .destination = reviewed.plan.destination,
        .operations = reviewed.plan.operations,
        .sources = {reviewed.sources[source_index].planned},
        .issues = reviewed.plan.issues,
    };
    auto refreshed = preflight_output_paths(source_plan, cancellation);
    if (!refreshed) {
        return std::unexpected(std::move(refreshed.error()));
    }
    if (!refreshed->ready() || refreshed->sources.size() != 1U) {
        const auto blocking = std::ranges::find_if(
            refreshed->issues, [](const auto& issue) { return issue.blocking; });
        return std::unexpected(apply_error(core::ErrorCode::conflict,
                                           blocking == refreshed->issues.end()
                                               ? "Source no longer passes filesystem preflight"
                                               : blocking->message,
                                           reviewed.sources[source_index].planned.source_raw_path,
                                           reviewed.sources[source_index].planned.target_raw_path));
    }
    return refreshed;
}

} // namespace

std::size_t FilePublicationApplyResult::committed_source_count() const noexcept {
    return static_cast<std::size_t>(std::ranges::count(sources,
                                                       FilePublicationApplySourceState::committed,
                                                       &FilePublicationApplySourceResult::state));
}

std::size_t FilePublicationApplyResult::unchanged_source_count() const noexcept {
    return static_cast<std::size_t>(std::ranges::count(sources,
                                                       FilePublicationApplySourceState::unchanged,
                                                       &FilePublicationApplySourceResult::state));
}

std::size_t FilePublicationApplyResult::failed_source_count() const noexcept {
    return static_cast<std::size_t>(std::ranges::count(sources,
                                                       FilePublicationApplySourceState::failed,
                                                       &FilePublicationApplySourceResult::state));
}

std::size_t FilePublicationApplyResult::cancelled_source_count() const noexcept {
    return static_cast<std::size_t>(std::ranges::count(sources,
                                                       FilePublicationApplySourceState::cancelled,
                                                       &FilePublicationApplySourceResult::state));
}

namespace {

// The sheet a CUE companion travels as -- its FILE names renamed
// as the plan renames the files beside it -- or none where it names none.
[[nodiscard]] std::optional<std::string> rewritten_cue(const OutputPathPreflight& preflight,
                                                       const std::size_t index) {
    const auto& planned = preflight.sources[index].planned;
    if (!planned.companion) {
        return std::nullopt;
    }
    std::string extension = std::filesystem::path{planned.source_raw_path}.extension().string();
    std::ranges::transform(extension, extension.begin(), [](const unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (extension != ".cue") {
        return std::nullopt;
    }
    const auto folder = std::filesystem::path{planned.source_raw_path}.parent_path();
    std::map<std::string, std::string> renamed;
    for (const auto& other : preflight.sources) {
        if (other.planned.companion || other.planned.no_change) {
            continue;
        }
        const std::filesystem::path from{other.planned.source_raw_path};
        const std::filesystem::path to{other.planned.target_raw_path};
        if (from.parent_path() == folder && from.filename() != to.filename()) {
            renamed[from.filename().native()] = to.filename().native();
        }
    }
    if (renamed.empty()) {
        return std::nullopt;
    }
    std::ifstream in{planned.source_raw_path, std::ios::binary};
    const std::string sheet{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
    return rewrite_cue_file_names(sheet, renamed);
}

// The rewritten sheet written as the prepared copy a publication puts in place.
[[nodiscard]] FilePublicationDestinationArtifactPreparer sheet_preparer(std::string sheet) {
    return [sheet = std::move(sheet)](
               const std::string& prepared_raw_path,
               const core::CancellationToken&) -> core::Result<core::LocalSourceRevision> {
        {
            std::ofstream out{prepared_raw_path, std::ios::binary | std::ios::trunc};
            out.write(sheet.data(), static_cast<std::streamsize>(sheet.size()));
            out.flush();
            if (!out) {
                return core::fail(core::ErrorCode::io, "the CUE sheet could not be written");
            }
        }
        auto revision = core::observe_local_source_revision(prepared_raw_path);
        if (!revision) {
            return core::fail(core::ErrorCode::io, "the CUE sheet written cannot be read");
        }
        return *revision;
    };
}

void remove_left_folders(FilePublicationApplyResult& result,
                         const std::optional<KeptFolders>& kept) {
    if (!kept) {
        return;
    }
    std::set<std::string> left;
    for (const auto& source : result.sources) {
        if (source.state != FilePublicationApplySourceState::committed ||
            source.publication == OutputPathPublicationKind::no_change ||
            source.target_raw_path.empty()) {
            continue;
        }
        const auto from = std::filesystem::path{source.source_raw_path}.parent_path();
        if (from != std::filesystem::path{source.target_raw_path}.parent_path()) {
            left.insert(from.native());
        }
    }
    result.removed_folder_raw_paths = operations::remove_left_folders(left, *kept);
}

[[nodiscard]] core::Result<void> mark_top(const OutputPathPreflight& preflight,
                                          const FilePublicationApplyOptions& options) {
    if (preflight.plan.folder_top && !options.kept_folders) {
        return std::unexpected(apply_error(
            core::ErrorCode::io, "The engine's own folders could not be read; nothing was moved"));
    }
    return options.kept_folders ? mark_folder_top(preflight.plan, *options.kept_folders)
                                : core::Result<void>{};
}

using State = FilePublicationApplySourceState;
using Kind = OutputPathPublicationKind;

struct MetadataWork {
    const std::vector<const metadata::MetadataWritePlanSource*>& sources;
    MetadataOperationJournal& journal;
    const MetadataDependentStateCommitter& update_tags;
    const DestinationArtifactDependentStateCommitter& update_artifact;
};

struct PublicationBatch {
    const OutputPathPreflight& preflight;
    FilePublicationJournal& journal;
    const FilePublicationDependentStateCommitter& update_path;
    const core::CancellationToken& cancellation;
    const MetadataWork* edits{nullptr};

    [[nodiscard]] const metadata::MetadataWritePlanSource* tags(std::size_t index) const {
        return edits ? edits->sources[index] : nullptr;
    }

    [[nodiscard]] core::Result<void> publish(FilePublicationApplySourceResult& result,
                                             DirectoryTopologyGroup* group) const;
    [[nodiscard]] FilePublicationApplyResult
    run(const FilePublicationApplyProgressCallback& progress, std::size_t parallelism) const;
};

core::Result<void> PublicationBatch::publish(FilePublicationApplySourceResult& result,
                                             DirectoryTopologyGroup* group) const {
    const auto index = result.source_index;
    const auto& reviewed = preflight.sources[index];
    const auto* source = tags(index);
    // An unchanged path reaches a worker only when the file has edits.
    if (reviewed.publication == Kind::no_change) {
        auto committed =
            commit_metadata_source(*source, edits->journal, edits->update_tags, cancellation);
        if (!committed) {
            return std::unexpected(std::move(committed.error()));
        }
        result.published_metadata = committed->document;
        result.metadata_commit = std::move(*committed);
        return {};
    }

    std::unique_lock<std::mutex> topology_lock;
    if (group) {
        topology_lock = std::unique_lock{group->mutex};
    }
    auto fresh = refresh_source_preflight(preflight, index, cancellation);
    if (!fresh) {
        return std::unexpected(std::move(fresh.error()));
    }
    const auto& target = fresh->sources.front();
    if (auto topology = require_reviewed_topology(reviewed, target, group); !topology) {
        return topology;
    }
    // Serialize only the members still responsible for creating directories.
    if (group && target.missing_directory_raw_paths.empty()) {
        topology_lock.unlock();
    }
    const auto created = [group](std::span<const std::string> paths) {
        if (group) {
            group->created_raw_paths.insert(paths.begin(), paths.end());
        }
    };
    std::optional<metadata::MetadataDocument> published_document;
    const auto commit = [&]() -> core::Result<FilePublicationCommitResult> {
        if (source) {
            const auto preparer =
                [source, &published_document](const std::string& prepared_raw_path,
                                              const core::CancellationToken& source_cancellation)
                -> core::Result<core::LocalSourceRevision> {
                auto prepared = metadata::prepare_qualified_metadata_write_copy(
                    *source, prepared_raw_path, source_cancellation);
                if (!prepared) {
                    return std::unexpected(std::move(prepared.error()));
                }
                published_document = std::move(prepared->document);
                return prepared->prepared_revision;
            };
            const auto dependent =
                [&published_document,
                 this](const FilePublicationCommitResult& committed) -> core::Result<void> {
                if (!published_document) {
                    return std::unexpected(
                        apply_error(core::ErrorCode::invariant,
                                    "Destination artifact reached dependent state without verified "
                                    "metadata",
                                    committed.source_raw_path, committed.target_raw_path));
                }
                return edits->update_artifact(committed, *published_document);
            };

            return commit_destination_artifact_publication(*fresh, 0U, journal, preparer, dependent,
                                                           cancellation, created);
        }
        if (auto sheet = rewritten_cue(preflight, index)) {
            return commit_destination_artifact_publication(*fresh, 0U, journal,
                                                           sheet_preparer(std::move(*sheet)),
                                                           update_path, cancellation, created);
        }
        switch (target.publication) {
        case Kind::same_filesystem_rename:
            return commit_same_filesystem_publication(*fresh, 0U, journal, update_path,
                                                      cancellation, created);
        case Kind::cross_filesystem_copy:
            return commit_cross_filesystem_publication(*fresh, 0U, journal, update_path,
                                                       cancellation, created);
        case Kind::no_change:
            break;
        }
        return std::unexpected(apply_error(core::ErrorCode::invariant,
                                           "Refreshed publication kind is invalid",
                                           result.source_raw_path, result.target_raw_path));
    };
    auto committed = commit();
    if (!committed) {
        return std::unexpected(std::move(committed.error()));
    }
    result.commit = std::move(*committed);
    result.published_metadata = std::move(published_document);
    return {};
}

FilePublicationApplyResult
PublicationBatch::run(const FilePublicationApplyProgressCallback& progress,
                      std::size_t parallelism) const {
    FilePublicationApplyResult result;
    result.sources.reserve(preflight.sources.size());
    std::size_t completed = 0U;
    std::mutex progress_mutex;
    const auto report = [&](const FilePublicationApplySourceResult& item) {
        if (!progress) {
            return;
        }
        std::scoped_lock lock{progress_mutex};
        if (item.state != State::running) {
            ++completed;
        }
        progress({.source_index = item.source_index,
                  .source_raw_path = item.source_raw_path,
                  .target_raw_path = item.target_raw_path,
                  .publication = item.publication,
                  .state = item.state,
                  .completed_sources = completed,
                  .total_sources = preflight.sources.size(),
                  .issue = item.issue});
    };

    struct Work {
        std::size_t index;
        DirectoryTopologyGroup* group;
    };
    std::unordered_map<std::string_view, DirectoryTopologyGroup> groups;
    std::vector<Work> work;
    work.reserve(preflight.sources.size());
    for (const auto& source : preflight.sources) {
        const auto index = result.sources.size();
        auto& item = result.sources.emplace_back();
        item.source_index = index;
        item.source_raw_path = source.planned.source_raw_path;
        item.target_raw_path = source.planned.target_raw_path;
        item.publication = source.publication;
        if (source.publication == Kind::no_change && !tags(index)) {
            item.state = State::unchanged;
            report(item);
            continue;
        }
        const auto& missing = source.missing_directory_raw_paths;
        auto* group = source.publication == Kind::no_change || missing.empty()
                          ? nullptr
                          : &groups[missing.front()];
        work.push_back({index, group});
    }

    const auto cancel = [&](FilePublicationApplySourceResult& item) {
        item.state = State::cancelled;
        item.issue =
            apply_error(core::ErrorCode::cancelled,
                        edits ? "Preparation Apply was cancelled before this source started"
                              : "File Apply was cancelled before this source started",
                        item.source_raw_path, item.target_raw_path);
        report(item);
    };
    std::atomic_size_t next{0U};
    const auto worker = [&] {
        while (!cancellation.is_cancellation_requested()) {
            const auto position = next.fetch_add(1U, std::memory_order_relaxed);
            if (position >= work.size()) {
                return;
            }
            const auto [index, group] = work[position];
            auto& item = result.sources[index];
            if (cancellation.is_cancellation_requested()) {
                cancel(item);
                return;
            }
            item.state = State::running;
            report(item);
            auto outcome = publish(item, group);
            if (outcome) {
                item.state = State::committed;
            } else {
                item.issue = std::move(outcome.error());
                item.state = item.issue->code == core::ErrorCode::cancelled ? State::cancelled
                                                                            : State::failed;
            }
            report(item);
        }
    };

    {
        const auto count = std::min(parallelism, work.size());
        std::vector<std::jthread> workers;
        workers.reserve(count);
        for (std::size_t i = 0U; i < count; ++i) {
            workers.emplace_back(worker);
        }
    }
    for (auto& item : result.sources) {
        if (item.state == State::pending) {
            cancel(item);
        }
    }
    return result;
}

} // namespace

core::Result<FilePublicationApplyResult>
apply_file_publications(const OutputPathPreflight& preflight, FilePublicationJournal& journal,
                        const FilePublicationDependentStateCommitter& dependent_state_committer,
                        const FilePublicationApplyProgressCallback& progress,
                        const core::CancellationToken& cancellation,
                        const FilePublicationApplyOptions& options) {
    if (!preflight.ready() || preflight.sources.size() != preflight.plan.sources.size() ||
        !dependent_state_committer || options.maximum_parallelism == 0U ||
        options.maximum_parallelism > maximum_apply_parallelism) {
        return std::unexpected(apply_error(
            core::ErrorCode::invalid_argument,
            "File Apply requires an entirely ready preflight, a dependent-state committer, and "
            "1–8 workers"));
    }

    if (auto marked = mark_top(preflight, options); !marked) {
        return std::unexpected(std::move(marked.error()));
    }
    SynchronizedJournal files{journal};
    const PublicationBatch batch{preflight, files, dependent_state_committer, cancellation};
    auto result = batch.run(progress, options.maximum_parallelism);
    result.cancellation_requested =
        cancellation.is_cancellation_requested() || result.cancelled_source_count() > 0U;
    remove_left_folders(result, options.kept_folders);
    return result;
}

core::Result<FilePublicationApplyResult> apply_preparation_publications(
    const PreparationPlan& plan, FilePublicationJournal& file_journal,
    MetadataOperationJournal& metadata_journal,
    const MetadataDependentStateCommitter& metadata_dependent_state_committer,
    const FilePublicationDependentStateCommitter& file_dependent_state_committer,
    const DestinationArtifactDependentStateCommitter& artifact_dependent_state_committer,
    const FilePublicationApplyProgressCallback& progress,
    const core::CancellationToken& cancellation, const FilePublicationApplyOptions& options) {
    if (!plan.ready() || !plan.has_path_operation() || !plan.path_preflight ||
        !metadata_dependent_state_committer || !file_dependent_state_committer ||
        !artifact_dependent_state_committer || options.maximum_parallelism == 0U ||
        options.maximum_parallelism > maximum_apply_parallelism) {
        return std::unexpected(apply_error(
            core::ErrorCode::invalid_argument,
            "Preparation Apply requires one ready path review, all dependent-state callbacks, "
            "and 1–8 workers"));
    }
    if (!plan.metadata) {
        return apply_file_publications(*plan.path_preflight, file_journal,
                                       file_dependent_state_committer, progress, cancellation,
                                       options);
    }

    const auto& preflight = *plan.path_preflight;
    std::vector<const metadata::MetadataWritePlanSource*> metadata_sources(preflight.sources.size(),
                                                                           nullptr);
    std::unordered_map<std::string_view, std::size_t> positions;
    positions.reserve(preflight.sources.size());
    for (std::size_t index = 0U; index < preflight.sources.size(); ++index) {
        positions.try_emplace(preflight.sources[index].planned.source_raw_path, index);
    }
    for (const auto& metadata_source : plan.metadata->sources) {
        const auto found = positions.find(metadata_source.raw_path);
        if (found == positions.end() || !metadata_source.expected_revision ||
            !metadata_source.observed_revision ||
            !core::same_file(metadata_source.raw_path, *metadata_source.expected_revision,
                             *metadata_source.observed_revision) ||
            !core::same_file(metadata_source.raw_path, *metadata_source.observed_revision,
                             preflight.sources[found->second].observed_revision)) {
            return std::unexpected(apply_error(
                core::ErrorCode::invalid_argument,
                "Preparation Apply metadata does not match its reviewed filesystem source",
                metadata_source.raw_path));
        }
        const auto index = found->second;
        if (metadata_sources[index] != nullptr) {
            return std::unexpected(
                apply_error(core::ErrorCode::invalid_argument,
                            "Preparation Apply contains duplicate metadata plans for one source",
                            metadata_source.raw_path));
        }
        metadata_sources[index] = &metadata_source;
    }

    // A file that moves writes its tags and embedded cover into
    // its new copy; its folder cover is written in the folder it moves to
    // once every file -- and what travels with them -- is there.
    std::deque<metadata::MetadataWritePlanSource> moving_metadata;
    std::vector<const metadata::FolderImageWritePlan*> folder_after(preflight.sources.size());
    for (std::size_t index = 0U; index < preflight.sources.size(); ++index) {
        const auto* metadata_source = metadata_sources[index];
        if (metadata_source == nullptr ||
            preflight.sources[index].publication == OutputPathPublicationKind::no_change ||
            !metadata_source->artwork || !metadata_source->artwork->folder_image) {
            continue;
        }
        folder_after[index] = &*metadata_source->artwork->folder_image;
        auto& stripped = moving_metadata.emplace_back(*metadata_source);
        if (metadata_source->artwork->embed) {
            auto embedded =
                std::make_shared<metadata::ArtworkWritePlanSource>(*metadata_source->artwork);
            embedded->folder_image.reset();
            stripped.artwork = std::move(embedded);
        } else {
            stripped.artwork.reset();
        }
        // Nothing left for the file itself: only moved.
        metadata_sources[index] =
            stripped.changes.empty() && !stripped.artwork ? nullptr : &stripped;
    }

    if (auto marked = mark_top(preflight, options); !marked) {
        return std::unexpected(std::move(marked.error()));
    }
    SynchronizedJournal files{file_journal};
    SynchronizedMetadataJournal tags{metadata_journal};
    const MetadataWork edits{metadata_sources, tags, metadata_dependent_state_committer,
                             artifact_dependent_state_committer};
    const PublicationBatch batch{preflight, files, file_dependent_state_committer, cancellation,
                                 &edits};
    auto result = batch.run(progress, options.maximum_parallelism);
    // The folder covers of the files that moved, in their new
    // folders: once each, kept as the files are, the image they replace --
    // the old cover that travelled along -- kept to undo.
    std::set<std::string> covered;
    for (std::size_t index = 0U; index < folder_after.size(); ++index) {
        auto& source_result = result.sources[index];
        if (!folder_after[index] ||
            source_result.state != FilePublicationApplySourceState::committed ||
            cancellation.is_cancellation_requested() ||
            !covered.insert(folder_after[index]->raw_path).second) {
            continue;
        }
        auto image = *folder_after[index];
        // The image it replaces came along with the album: the same image,
        // where a copy across filesystems gave it another revision.
        if (image.original) {
            if (auto there = metadata::read_artwork_image_file(image.raw_path);
                there && there->content_fingerprint == image.original->content_fingerprint) {
                image.original = std::move(*there);
            }
        }
        auto written = commit_folder_image(image, metadata_journal, cancellation);
        if (written) {
            source_result.folder_image_commit = std::move(*written);
        } else {
            source_result.issue =
                apply_error(written.error().code,
                            "Moved; its folder cover was not saved: " + written.error().message,
                            source_result.source_raw_path, source_result.target_raw_path);
            source_result.state = FilePublicationApplySourceState::failed;
        }
    }
    result.cancellation_requested =
        cancellation.is_cancellation_requested() || result.cancelled_source_count() > 0U;
    remove_left_folders(result, options.kept_folders);
    return result;
}

} // namespace trackknife::operations
