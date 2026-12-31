// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/tagger_session.hpp"

#include "bench/metadata_dialog_helpers.hpp"
#include "bench/metadata_grid_model.hpp"
#include "bench/settings_keys.hpp"
#include "uicommon/debug_log.hpp"
#include "workspace/apply_progress.hpp"
#include "workspace/preparation_planning.hpp"

#include <algorithm>
#include <concepts>
#include <numeric>
#include <unordered_set>
#include <utility>
#include <variant>

namespace trackknife::bench {

// Build the report on the worker while it still owns the reviewed plan.
// Keep the original outcome for the workspace's list and library updates.
struct TaggerSession::AppliedWrite {
    core::Result<
        std::variant<operations::MetadataApplyResult, operations::FilePublicationApplyResult>>
        outcome;
    RereadPaths paths;
    std::set<std::string> saved_artwork;
    std::vector<operations::UndoRequest> undo;
    std::vector<PreparationFeedbackRow> problems;
    QStringList notes;
    std::shared_ptr<const metadata::MetadataWritePlan> retry;
    std::size_t saved{}, failed{}, stopped{};

    static auto reporting(auto apply) {
        return
            [apply = std::move(apply)](const auto& plan, const auto& progress, const auto& cancel) {
                return AppliedWrite{plan, apply(plan, progress, cancel)};
            };
    }

    void problem(const auto& item, const std::string& path) {
        using State = decltype(item.state);
        if (item.state == State::failed)
            ++failed;
        else
            ++stopped;

        const auto detail = [&] {
            if (item.issue)
                return display_utf8(item.issue->message);
            if (item.state == State::failed)
                return QStringLiteral("Failed");
            if (item.state == State::cancelled)
                return QStringLiteral("Cancelled");
            if (item.state == State::pending)
                return QStringLiteral("Waiting");
            return std::same_as<State, operations::MetadataApplySourceState>
                       ? QStringLiteral("Saving")
                       : QStringLiteral("Changing");
        };
        problems.push_back({display_raw_path(path), detail()});
    }

    AppliedWrite(const metadata::MetadataWritePlan& reviewed,
                 core::Result<operations::MetadataApplyResult> result)
        : outcome(std::move(result)) {
        if (!outcome)
            return;
        using State = operations::MetadataApplySourceState;
        const auto& tags = std::get<operations::MetadataApplyResult>(*outcome);
        std::unordered_set<std::string_view> unfinished;
        for (const auto& source : tags.sources) {
            if (source.state == State::committed) {
                ++saved;
                saved_artwork.insert(source.raw_path);
            } else {
                problem(source, source.raw_path);
                if (!source.commit &&
                    (source.state == State::failed || source.state == State::cancelled))
                    unfinished.insert(source.raw_path);
            }
            if (source.commit) {
                paths.emplace(source.raw_path, source.raw_path);
                if (!source.commit->journal_id.is_nil())
                    undo.push_back({operations::UndoKind::metadata, source.commit->journal_id});
            }
        }
        std::ranges::reverse(undo);
        const auto count = [&](const auto& file, const auto& path) {
            if (file.state == State::committed)
                ++saved;
            else
                problem(file, path);
        };
        for (const auto& sheet : tags.cue_sheets)
            count(sheet, sheet.raw_cue_path);
        for (const auto& sidecar : tags.sidecars)
            count(sidecar, sidecar.raw_audio_path);

        // A retry is only for independent media files. Keep the exact
        // revisions and fingerprints of unfinished files in reviewed order.
        if (unfinished.empty() || !reviewed.cue_sheets.empty() || !reviewed.sidecars.empty() ||
            !tags.cue_sheets.empty() || !tags.sidecars.empty())
            return;
        auto remaining = std::make_shared<metadata::MetadataWritePlan>();
        remaining->patch_count = reviewed.patch_count;
        remaining->sources.reserve(unfinished.size());
        for (const auto& source : reviewed.sources) {
            if (unfinished.contains(source.raw_path) && !saved_artwork.contains(source.raw_path) &&
                !paths.contains(source.raw_path))
                remaining->sources.push_back(source);
        }
        if (remaining->ready())
            retry = std::move(remaining);
    }

    AppliedWrite(const operations::PreparationPlan&,
                 core::Result<operations::FilePublicationApplyResult> result)
        : outcome(std::move(result)) {
        if (!outcome)
            return;
        using State = operations::FilePublicationApplySourceState;
        using Kind = operations::UndoKind;
        const auto& files = std::get<operations::FilePublicationApplyResult>(*outcome);
        const auto keep = [](auto& batch, Kind kind, const auto& commit) {
            if (commit && !commit->journal_id.is_nil())
                batch.push_back(operations::UndoRequest{kind, commit->journal_id});
        };
        std::vector<operations::UndoRequest> covers;
        for (const auto& source : files.sources) {
            const auto& path = source.source_raw_path;
            if (source.commit) {
                // A limitation of the destination filesystem can affect every
                // file. Log each occurrence but show the note only once.
                for (const auto& note : source.commit->notes) {
                    const auto text = display_utf8(note);
                    qCDebug(tkDebug).noquote() << display_raw_path(path) << ":" << text;
                    if (!notes.contains(text))
                        notes.push_back(text);
                }
            }
            if (source.state == State::unchanged)
                continue;
            if (source.state != State::committed) {
                problem(source, path);
                continue;
            }
            ++saved;
            saved_artwork.insert(path);
            paths.insert_or_assign(path,
                                   source.target_raw_path.empty() ? path : source.target_raw_path);
            keep(undo, Kind::metadata, source.metadata_commit);
            keep(undo, Kind::publication, source.commit);
            keep(covers, Kind::metadata, source.folder_image_commit);
        }
        // Restore the cover that travelled with the album before moving
        // its files back, then undo each file's tag changes after its move.
        std::ranges::reverse(undo);
        undo.insert(undo.begin(), covers.begin(), covers.end());
    }
};

void TaggerSession::invalidateWritePlan() {
    pending_plan_.reset();
    ++write_plan_generation_;
    write_plan_cancellation_.request_cancellation();
    write_plan_cancellation_ = core::CancellationSource{};
    updateApplySummary();
    emit changed();
}

void TaggerSession::startWritePlan() {
    // Identify stages each album separately, including time spent waiting
    // for the archive listing before any image download starts.
    if (fetchingCovers() || artwork_operation_running_ || applyRunning() || write_plan_running_) {
        return;
    }
    // Never a plan from cached tags.
    if (provisional_) {
        setStatus(QStringLiteral("Save waits for the tags to be read"));
        emit changed();
        return;
    }
    // Converted first; the rest is done to what was made, once it
    // is read (finishSelection calls this again).
    if (convertOnApply()) {
        startConversion();
        return;
    }
    const auto refuse = [this](const QString& text) {
        setStatus(text);
        emit changed();
    };
    // The file a track is a part of is the others' too: named after one of
    // them, or moved for it, it would be lost to its sheet.
    if ((rename_files_ || move_files_) && grid_model_ != nullptr) {
        const auto& selection = grid_model_->selection();
        for (std::size_t item = 0U; item < selection.item_count(); ++item) {
            if (selection.source(item).logical_track) {
                refuse(QStringLiteral("Nothing was changed · Tracks inside a larger file cannot be "
                                      "renamed or moved: check “%1” under Actions to make a file "
                                      "of each")
                           .arg(convertText()));
                return;
            }
        }
    }
    // ReplayGain first, into the draft; then this again, writing it all.
    if (replaygain_on_apply_ && !std::exchange(gains_measured_, false) && grid_model_ != nullptr) {
        std::vector<std::size_t> all(grid_model_->selection().item_count());
        std::iota(all.begin(), all.end(), std::size_t{0U});
        if (auto items = itemsNeedingGain(std::move(all)); !items.empty()) {
            apply_after_gains_ = measureBeforeWrite(std::move(items));
            if (apply_after_gains_) {
                return;
            }
        }
    }
    auto artwork_intents = artwork_ != nullptr ? artwork_->pendingIntents()
                                               : std::vector<metadata::ArtworkWritePlanIntent>{};
    const operations::PreparationOperationSelection operation_selection{
        .save_tags = save_tags_ || !artwork_intents.empty(),
        .rename_files = rename_files_,
        .move_files = move_files_,
        .replaygain = false,
    };
    const auto cover_policy = SettingsKeys::artworkPolicy();
    const auto has_path_operation =
        operation_selection.rename_files || operation_selection.move_files;
    auto homes = unplacedHomes();
    if (grid_model_ == nullptr ||
        (!operation_selection.save_tags && !has_path_operation && homes.empty())) {
        return;
    }
    std::optional<operations::OutputLayoutProfile> output_layout;
    std::optional<operations::DestinationProfile> destination;
    if (has_path_operation) {
        if (!editing_output_layout_id_) {
            refuse(QStringLiteral("Select a saved naming layout before applying"));
            return;
        }
        const auto layout = std::ranges::find(output_layout_catalog_, *editing_output_layout_id_,
                                              &persistence::SavedOutputLayoutProfile::id);
        if (layout == output_layout_catalog_.end()) {
            refuse(QStringLiteral("The selected naming layout is unavailable"));
            return;
        }
        output_layout = layout->profile;
        if (operation_selection.move_files) {
            destination = moveDestination();
            if (!destination) {
                refuse(QStringLiteral("Choose where to move to before applying"));
                return;
            }
        }
    }
    auto draft = save_tags_ ? grid_model_->patches() : metadata::StagedMetadataPatchSet{};
    if (grid_model_->selection().item_count() == 0U ||
        (draft.empty() && !has_path_operation && artwork_intents.empty() && homes.empty())) {
        return;
    }

    ++write_plan_generation_;
    write_plan_job_generation_ = write_plan_generation_;
    write_plan_cancellation_.request_cancellation();
    write_plan_cancellation_ = core::CancellationSource{};
    PreparationRequest request{
        .selection = grid_model_->sharedSelection(),
        .draft = std::move(draft),
        .operations = operation_selection,
        .layout = std::move(output_layout),
        .destination = std::move(destination),
        .options = writePlanOptions(),
        .artwork = std::move(artwork_intents),
        .cover_policy = cover_policy,
        .tools = services_.tools,
        .homes = std::move(homes),
    };
    const auto cancellation = write_plan_cancellation_.token();
    write_plan_running_ = true;
    awake_ = KeepAwake::hold(QStringLiteral("Writing tags"));
    if (artwork_ != nullptr) {
        artwork_->setWorking(true);
    }
    setStatus(QStringLiteral("Checking files…"));
    emit changed();
    write_plan_watcher_.setFuture(
        QtConcurrent::run([request = std::move(request), cancellation]() mutable {
            // WYSIWYG apply: the plan writes exactly the staged draft.
            return std::make_shared<WritePlanResult>(
                planPreparation(std::move(request), cancellation).transform(reviewPreparation));
        }));
}

void TaggerSession::finishWritePlan() {
    const auto generation = write_plan_job_generation_;
    const auto result = write_plan_watcher_.result();
    write_plan_running_ = false;
    if (!applyRunning()) {
        awake_.reset();
    }
    if (artwork_ != nullptr) {
        artwork_->setWorking(false);
    }
    if (generation != write_plan_generation_) {
        emit changed();
        return;
    }
    if (!result || !*result) {
        const auto message = result ? display_utf8(result->error().message)
                                    : QStringLiteral("The preparation task returned no result");
        setStatus(QStringLiteral("Nothing was changed · %1").arg(message));
        emit changed();
        return;
    }

    auto& review = **result;
    if (review.moving_from_cover_folder) {
        setStatus(QStringLiteral("Save folder covers before moving these files away from them"));
        emit changed();
        return;
    }
    if (review.plan) {
        emit changed();
        if (review.covers.empty()) {
            startApply(std::move(review.plan));
        } else {
            pending_plan_ = std::move(review.plan);
            emit folderImagesReviewRequested(std::move(review.covers));
        }
        return;
    }
    if (readAgain(metadata::MetadataReread::changed, review.changed))
        return;

    const auto count = review.problems.size();
    const auto noun = pluralized(count, QStringLiteral("problem"), QStringLiteral("problems"));
    setStatus(QStringLiteral("Nothing was changed · %1 %2").arg(count).arg(noun));
    emit changed();
    showFeedback(
        QStringLiteral("Apply blocked"),
        QStringLiteral("Nothing was changed. Fix the %1 below, then apply again.").arg(noun),
        std::move(review.problems));
}

void TaggerSession::folderImagesReviewed(const bool accepted) {
    auto plan = std::move(pending_plan_);
    if (accepted && plan) {
        startApply(std::move(plan));
    }
}

void TaggerSession::showFeedback(const QString& title, const QString& summary,
                                 std::vector<PreparationFeedbackRow> rows,
                                 const bool retry_offered) {
    emit feedbackRequested(title, summary, std::move(rows), retry_offered);
}

void TaggerSession::feedbackFinished() {
    retry_plan_.reset();
    if (!written_paths_.empty()) {
        written_status_ = status_;
        readWrittenAgain();
    } else {
        emit changed();
    }
}

void TaggerSession::requestApplyStop() {
    if (!applyRunning() || apply_stop_requested_) {
        return;
    }
    apply_stop_requested_ = true;
    apply_cancellation_.request_cancellation();
    setStatus(QStringLiteral("Stopping after the files already in progress are safe…"));
    emit changed();
}

void TaggerSession::startApply(std::shared_ptr<const operations::PreparationPlan> plan) {
    if (!plan || !plan->ready() || applyRunning()) {
        return;
    }
    apply_committed_ = false;
    retry_plan_.reset();
    if (plan->has_path_operation()) {
        startFileApply(std::move(plan));
        return;
    }
    if (plan->metadata)
        startMetadataApply({plan, &*plan->metadata});
}

void TaggerSession::retryUnfinished() {
    auto plan = std::move(retry_plan_);
    if (plan) {
        startMetadataApply(std::move(plan));
    }
}

void TaggerSession::startMetadataApply(std::shared_ptr<const metadata::MetadataWritePlan> plan) {
    auto applier = services_.plan_applier_factory ? services_.plan_applier_factory()
                                                  : MetadataWritePlanApplier{};
    if (!applier) {
        showStickyStatus(QStringLiteral("Metadata Apply is unavailable"));
        return;
    }
    beginApply(ApplyKind::tags, plan->sources.size());
    runApply(apply_watcher_, std::move(plan), AppliedWrite::reporting(std::move(applier)),
             apply_progress_, apply_cancellation_.token());
}

void TaggerSession::startFileApply(std::shared_ptr<const operations::PreparationPlan> plan) {
    auto applier = plan->path_preflight && services_.file_plan_applier_factory
                       ? services_.file_plan_applier_factory()
                       : FilePublicationPlanApplier{};
    if (!applier) {
        showStickyStatus(QStringLiteral("File publication Apply is unavailable"));
        return;
    }
    beginApply(ApplyKind::files, plan->path_preflight->sources.size());
    runApply(apply_watcher_, std::move(plan), AppliedWrite::reporting(std::move(applier)),
             apply_progress_, apply_cancellation_.token());
}

void TaggerSession::beginApply(ApplyKind kind, std::size_t count) {
    apply_cancellation_.request_cancellation();
    apply_cancellation_ = core::CancellationSource{};
    apply_kind_ = kind;
    apply_progress_ = std::make_shared<ApplyProgress>(count);
    apply_stop_requested_ = false;
    awake_ = KeepAwake::hold(kind == ApplyKind::convert ? QStringLiteral("Converting")
                                                        : QStringLiteral("Writing tags"));
    if (artwork_ != nullptr) {
        artwork_->setWorking(true);
    }
    apply_progress_timer_.start();
    updateApplyProgress();
}

void TaggerSession::endApply() {
    apply_progress_timer_.stop();
    apply_progress_.reset();
    awake_.reset();
    if (artwork_ != nullptr) {
        artwork_->setWorking(false);
    }
}

void TaggerSession::updateApplyProgress() {
    if (!apply_progress_) {
        return;
    }
    progress_maximum_ = static_cast<int>(apply_progress_->total.load());
    progress_value_ = static_cast<int>(apply_progress_->completed.load());
    const auto suffix = apply_stop_requested_ ? QStringLiteral(" · stopping…") : QString{};
    if (apply_kind_ == ApplyKind::convert) {
        setStatus(QStringLiteral("Converting · %1 of %2 files%3")
                      .arg(progress_value_)
                      .arg(progress_maximum_)
                      .arg(suffix));
    } else {
        setStatus(QStringLiteral("%1 · %2 of %3%4")
                      .arg(apply_kind_ == ApplyKind::files ? QStringLiteral("Updating files")
                                                           : QStringLiteral("Saving metadata"))
                      .arg(progress_value_)
                      .arg(progress_maximum_)
                      .arg(suffix));
    }
    emit changed();
}

void TaggerSession::finishApply() {
    endApply();
    ++write_plan_generation_;
    const auto result = apply_watcher_.result();
    if (!result || !result->outcome) {
        const bool files = apply_kind_ == ApplyKind::files;
        const auto message = result ? display_utf8(result->outcome.error().message)
                                    : QStringLiteral("The Apply task returned no result");
        const auto title = files ? QStringLiteral("Updating files failed")
                                 : QStringLiteral("Saving metadata failed");
        setStatus(title + QStringLiteral(" · ") + message);
        emit changed();
        showFeedback(title, message, {});
        return;
    }
    auto write = std::move(*result);
    apply_committed_ = apply_committed_ || write.saved > 0;
    const auto* files = std::get_if<operations::FilePublicationApplyResult>(&*write.outcome);
    if (files) {
        if (services_.file_apply_observer)
            services_.file_apply_observer(*files);
    } else if (services_.apply_observer) {
        services_.apply_observer(std::get<operations::MetadataApplyResult>(*write.outcome));
    }
    // A retry adds to what the first try wrote until feedback is dismissed.
    if (written_paths_.empty())
        written_paths_ = std::move(write.paths);
    else
        written_paths_.merge(write.paths);
    rememberWrite(std::move(write.undo));
    if (artwork_ && artwork_->hasPendingChanges())
        artwork_->clearSavedArtwork(write.saved_artwork);
    if (write.problems.empty()) {
        written_status_ =
            (files ? QStringLiteral("Updated %1 %2") : QStringLiteral("Saved %1 %2"))
                .arg(write.saved)
                .arg(pluralized(write.saved, QStringLiteral("file"), QStringLiteral("files")));
        if (files && !files->removed_folder_raw_paths.empty()) {
            const auto removed = files->removed_folder_raw_paths.size();
            written_status_ +=
                QStringLiteral(", removed %1 empty %2")
                    .arg(removed)
                    .arg(pluralized(removed, QStringLiteral("folder"), QStringLiteral("folders")));
        }
        setStatus(written_status_);
        emit changed();
        if (!write.notes.isEmpty())
            emit statusMessage(written_status_ + QStringLiteral(". ") +
                               write.notes.join(QStringLiteral(". ")) + QStringLiteral("."));
        readWrittenAgain();
        return;
    }
    retry_plan_ = std::move(write.retry);
    const auto status = (files ? QStringLiteral("%1 updated · %2 failed · %3 stopped")
                               : QStringLiteral("%1 saved · %2 failed · %3 stopped"))
                            .arg(write.saved)
                            .arg(write.failed)
                            .arg(write.stopped);
    const auto summary =
        status +
        (files ? QStringLiteral(". Updated files are done; the files below were not touched.")
               : QStringLiteral(". Saved files are done; the files below need attention. Files "
                                "with recovery problems may already have changed."));
    const bool stopped = write.stopped > 0 && write.failed == 0;
    const auto title =
        files
            ? (stopped ? QStringLiteral("Update stopped") : QStringLiteral("Updated with problems"))
            : (stopped ? QStringLiteral("Save stopped") : QStringLiteral("Saved with problems"));
    setStatus(status);
    emit changed();
    showFeedback(title, summary, std::move(write.problems), retry_plan_ != nullptr);
}

} // namespace trackknife::bench
