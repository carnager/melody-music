// SPDX-License-Identifier: GPL-3.0-only

// Files and folders opened into a list: walked and read by this computer's
// engine, one opening at a time.

#include "workspace/file_opening.hpp"

#include "bench/bench_main_window_helpers.hpp"
#include "workspace/workspace.hpp"
#include "workspace/workspace_view.hpp"

#include <QtConcurrent/QtConcurrentRun>

#include <format>
#include <string>
#include <utility>
#include <vector>

namespace trackknife::bench {
namespace {

// An item the engine opened as the list item a tab's rows are
// made from -- a sheet's words at sidecar provenance and its ReplayGain at
// segment provenance, as a sheet is read for both.
persistence::ListItem list_item_of_opened(persistence::EngineListItem item) {
    persistence::ListItem listed{.entry_id = item.entry_id,
                                 .profile_id = std::nullopt,
                                 .source_reference = std::move(item.raw_path),
                                 .logical_reference = std::move(item.logical_reference),
                                 .segment = item.segment,
                                 .source_selection = item.source_selection,
                                 .duration_ms = item.duration_ms,
                                 .source_revision = std::nullopt,
                                 .fields = {}};
    const auto add = [&listed](const char* name, std::string value,
                               const metadata::FieldProvenance provenance) {
        if (!value.empty()) {
            listed.fields.push_back(persistence::SnapshotField{.name = {},
                                                               .value = std::move(value),
                                                               .native_name = name,
                                                               .provenance = provenance});
        }
    };
    using metadata::FieldProvenance;
    add("TITLE", std::move(item.title), FieldProvenance::sidecar);
    add("ARTIST", std::move(item.artist), FieldProvenance::sidecar);
    add("ALBUM", std::move(item.album), FieldProvenance::sidecar);
    add("ALBUMARTIST", std::move(item.album_artist), FieldProvenance::sidecar);
    add("DATE", std::move(item.date), FieldProvenance::sidecar);
    if (item.replay_gain) {
        const auto& gain = *item.replay_gain;
        const auto db = [](const std::optional<double>& value) {
            return value ? std::format("{:.2f} dB", *value) : std::string{};
        };
        const auto peak = [](const std::optional<double>& value) {
            return value ? std::format("{:.6f}", *value) : std::string{};
        };
        add("REPLAYGAIN_TRACK_GAIN", db(gain.track_gain_db), FieldProvenance::segment);
        add("REPLAYGAIN_TRACK_PEAK", peak(gain.track_peak), FieldProvenance::segment);
        add("REPLAYGAIN_ALBUM_GAIN", db(gain.album_gain_db), FieldProvenance::segment);
        add("REPLAYGAIN_ALBUM_PEAK", peak(gain.album_peak), FieldProvenance::segment);
    }
    return listed;
}

} // namespace

FileOpening::FileOpening(Workspace& workspace) : QObject(&workspace), workspace_(workspace) {}

void FileOpening::open(std::vector<std::string> raw_paths, QString target_document_id,
                       const int insertion_row, const bool replace_and_play) {
    // Opened by this computer's engine -- one at a time, and not
    // before it is reached, as at a start with files to open.
    if (workspace_.fileWorkOf(EngineKey::local()) == nullptr) {
        workspace_.view()->showMessage(tr("Opening as soon as this computer's engine is reached"),
                                       5'000);
    }
    pending_.push_back(PendingDiscovery{.raw_paths = std::move(raw_paths),
                                        .target_document_id = std::move(target_document_id),
                                        .insertion_row = insertion_row,
                                        .replace_and_play = replace_and_play});
    openNext();
}

void FileOpening::openNext() {
    if (running_ || pending_.empty() || workspace_.fileWorkOf(EngineKey::local()) == nullptr) {
        return;
    }
    auto next = std::move(pending_.front());
    pending_.pop_front();
    auto raw_paths = std::move(next.raw_paths);
    auto target_document_id = std::move(next.target_document_id);
    const auto insertion_row = next.insertion_row;
    const auto replace_and_play = next.replace_and_play;
    running_ = true;
    target_document_ = std::move(target_document_id);
    insertion_row_ = insertion_row;
    const auto* target = workspace_.tabForDocument(target_document_);
    insertion_anchor_ = target ? target->model->index(insertion_row, 0) : QModelIndex{};
    anchored_ = insertion_anchor_.isValid();
    replace_and_play_ = replace_and_play;
    connect(&watcher_, &QFutureWatcher<DiscoveryOutcome>::finished, this, &FileOpening::finish,
            Qt::SingleShotConnection);
    // What was opened is this computer's, walked and read by its
    // engine; the rows then fill as every tab's do.
    watcher_.setFuture(QtConcurrent::run(
        [work = workspace_.fileWorkOf(EngineKey::local()), paths = std::move(raw_paths)] {
            DiscoveryOutcome outcome;
            if (!work) {
                outcome.failure = tr("this computer's engine is not reached");
                return outcome;
            }
            auto opened = work->open_paths(paths);
            if (!opened) {
                outcome.failure = QString::fromStdString(opened.error().message);
                return outcome;
            }
            outcome.unopened = opened->unopened;
            outcome.truncated = opened->truncated;
            std::vector<persistence::ListItem> items;
            items.reserve(opened->items.size());
            for (auto& item : opened->items) {
                items.push_back(list_item_of_opened(std::move(item)));
            }
            outcome.rows = rowsOfItems(items);
            return outcome;
        }));
}

void FileOpening::finish() {
    running_ = false;
    auto result = watcher_.result();
    auto* tab = workspace_.tabForDocument(target_document_);
    if (tab == nullptr || (anchored_ && !insertion_anchor_.isValid())) {
        openNext();
        return;
    }
    // This computer's files found for another engine's list: each as that
    // engine reaches it -- the library's music mounted here, say. The rest
    // can play only here: into a list of this computer's, not left out.
    if (const auto into = EngineKey::of(tab->document); !into.isLocal() && !result.rows.empty()) {
        std::vector<LocalTrackRow> reached;
        std::vector<LocalTrackRow> here;
        for (auto& row : result.rows) {
            if (auto translated =
                    workspace_.crossEnginePath(row.raw_path, EngineKey::local(), into)) {
                row.raw_path = std::move(*translated);
                // Known of the file here says nothing of it there.
                row.source_revision.reset();
                reached.push_back(std::move(row));
            } else {
                here.push_back(std::move(row));
            }
        }
        result.rows = std::move(reached);
        if (!here.empty()) {
            const auto count = static_cast<int>(here.size());
            auto* local = workspace_.addList(
                persistence::ListDocument{.id = core::StableId::random(),
                                          .kind = persistence::ListKind::scratch,
                                          .name = utf8Bytes(tr("On this computer")),
                                          .pinned = false,
                                          .dirty = false,
                                          .items = {},
                                          .engine = {}},
                result.rows.empty());
            local->model->appendRows(std::move(here), -1);
            workspace_.markTabDirty(*local);
            workspace_.enqueueUnprobedRows(*local);
            workspace_.syncArtwork(*local);
            workspace_.schedulePersist();
            workspace_.view()->showMessage(
                tr("%n track(s) not in %1's library went into a list of this "
                   "computer's, played here",
                   nullptr, count)
                    .arg(workspace_.engineName(into)),
                8'000);
        }
    }
    if (!result.rows.empty() && (!replace_and_play_ || !result.cancelled)) {
        if (replace_and_play_) {
            tab->model->replaceRows(std::move(result.rows), true);
            workspace_.playRow(*tab, 0);
        } else {
            tab->model->appendRows(std::move(result.rows),
                                   anchored_ ? insertion_anchor_.row() : insertion_row_);
        }
        workspace_.markTabDirty(*tab);
        workspace_.enqueueUnprobedRows(*tab);
        workspace_.syncArtwork(*tab);
    }
    if (!result.failure.isEmpty()) {
        workspace_.view()->showMessage(tr("Nothing could be opened: %1").arg(result.failure),
                                       5'000);
    } else if (result.unopened > 0U) {
        workspace_.view()->showMessage(
            QStringLiteral("%1 entr%2 could not be opened")
                .arg(result.unopened)
                .arg(result.unopened == 1U ? QStringLiteral("y") : QStringLiteral("ies")),
            5'000);
    }
    if (result.truncated) {
        workspace_.view()->showMessage(QStringLiteral("Folder scan hit the file limit"), 5'000);
    }
    openNext();
}

void FileOpening::finishNow() {
    if (watcher_.isRunning()) {
        watcher_.waitForFinished();
    }
    running_ = false;
}

} // namespace trackknife::bench
