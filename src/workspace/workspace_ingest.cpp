// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/desktop_presence.hpp"
#include "workspace/workspace.hpp"

#include "bench/bench_main_window_helpers.hpp"
#include "trackknife/formats/cue_sheet.hpp"
#include "trackknife/loudness/replaygain.hpp"
#include "trackknife/metadata/flac_mapping.hpp"
#include "trackknife/metadata/local_reader.hpp"
#include "trackknife/metadata/loudness_sidecar.hpp"
#include "uicommon/local_artwork.hpp"
#include "workspace/workspace_view.hpp"

#include <QSettings>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <limits>
#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if defined(MELODY_THREAD_SANITIZER)
extern "C" void __tsan_acquire(void* address);
extern "C" void __tsan_release(void* address);
#endif

namespace trackknife::bench {
namespace {

// What a row showed before its file was read stays where the file has no
// tag for it: a queue entry another client gave its title and album, say,
// for a file without tags. A file's own tags always win.
void keep_what_the_file_lacks(LocalTrackRow& filled, const LocalTrackRow& had) {
    const auto keep = [&filled](std::string& value, const std::string& before,
                                const std::initializer_list<std::string_view> names) {
        const bool tagged = std::ranges::any_of(names, [&filled](const std::string_view name) {
            return filled.metadata.first_effective_value(name).has_value();
        });
        if (!tagged && !before.empty()) {
            value = before;
        }
    };
    keep(filled.title, had.title, {"title"});
    keep(filled.artist, had.artist, {"artist"});
    keep(filled.album, had.album, {"album"});
    keep(filled.album_artist, had.album_artist, {"albumartist"});
    keep(filled.date, had.date, {"date"});
    keep(filled.track_number, had.track_number, {"tracknumber"});
}

} // namespace

// A tab's rows that are bare paths -- dragged in, opened, taken
// over from a queue, or followed to where a file moved -- are filled in by
// the engine the tab is of, as every tab is: from its index, or from the
// file when the index does not have it. A file it cannot read keeps the row
// it had and is not asked about again: left unanswered, it would be asked
// on every look at the tab, ahead of everything else on the connection.
void Workspace::enqueueUnprobedRows(ListTab& tab) {
    // Asked of the engine the tab is of -- not reached, nothing to ask.
    auto* source = catalogueOf(EngineKey::of(tab.document));
    if (source == nullptr) {
        return;
    }
    std::vector<std::string> paths;
    std::unordered_set<std::string> asked;
    for (const auto& row : tab.model->rows()) {
        // A CUE track's title is its own, not the file's.
        if (!row.probed && !row.segment && asked.insert(row.raw_path).second) {
            paths.push_back(row.raw_path);
        }
    }
    if (paths.empty()) {
        return;
    }
    // Opened here, used there: it holds its own reference to the connection,
    // and connects there, not on this thread.
    std::shared_ptr<engine::Catalogue> catalogue{source->openDeferred()};
    using Found = std::vector<persistence::LibraryTrackSnapshot>;
    auto* watcher = new QFutureWatcher<Found>(this);
    const auto id = QString::fromStdString(tab.document.id.to_string());
    connect(watcher, &QFutureWatcher<Found>::finished, this,
            [this, watcher, id, asked = std::move(asked)] {
                watcher->deleteLater();
                auto found = watcher->result();
                auto* target = tabForDocument(id);
                if (target == nullptr) {
                    return;
                }
                std::unordered_map<std::string, LocalTrackRow> by_path;
                for (auto& snapshot : found) {
                    auto row = cached_library_row(std::move(snapshot));
                    auto path = row.raw_path;
                    by_path.emplace(std::move(path), std::move(row));
                }
                bool applied = false;
                for (int row = 0; row < target->model->rowCount(); ++row) {
                    const auto& current = target->model->rows()[static_cast<std::size_t>(row)];
                    if (current.probed || current.segment || !asked.contains(current.raw_path)) {
                        continue;
                    }
                    const auto match = by_path.find(current.raw_path);
                    auto filled = match != by_path.end() ? match->second : current;
                    keep_what_the_file_lacks(filled, current);
                    filled.selection = current.selection;
                    std::vector<LocalTrackRow> one;
                    one.push_back(std::move(filled));
                    applied =
                        target->model->applyProbeRows(current.raw_path, row, std::move(one)) ||
                        applied;
                }
                if (applied) {
                    schedulePersist();
                    syncArtwork(*target);
                }
            });
    watcher->setFuture(QtConcurrent::run([catalogue, paths = std::move(paths)] {
        auto read = catalogue->read_tracks(paths, {});
        return read ? std::move(*read) : Found{};
    }));
}

void Workspace::insertRemotePaths(ListTab& tab, std::vector<std::string> raw_paths,
                                  const int insertion_row) {
    std::vector<LocalTrackRow> rows;
    rows.reserve(raw_paths.size());
    for (auto& raw_path : raw_paths) {
        LocalTrackRow row;
        row.raw_path = std::move(raw_path);
        row.title = core::display_raw_path(row.raw_path.substr(row.raw_path.find_last_of('/') + 1));
        rows.push_back(std::move(row));
    }
    if (rows.empty()) {
        return;
    }
    tab.model->appendRows(std::move(rows), insertion_row);
    markTabDirty(tab);
    enqueueUnprobedRows(tab);
}

// A tab's cover of a track, asked of the engine holding it.
[[nodiscard]] static CoverLoader::Fetch cover_of(std::shared_ptr<engine::Catalogue> engine,
                                                 std::string raw_path) {
    return [engine = std::move(engine),
            raw_path = std::move(raw_path)](const core::CancellationToken& cancellation) {
        return engine->artwork(raw_path, cancellation);
    };
}

void Workspace::syncArtwork(ListTab& tab) {
    // A tab's covers come from its engine, as its rows do --
    // this computer's as well as one elsewhere, of which nothing need be
    // mounted here.
    auto* source = catalogueOf(EngineKey::of(tab.document));
    if (source == nullptr) {
        return;
    }
    std::shared_ptr<engine::Catalogue> engine{source->openDeferred()};
    const auto& rows = tab.model->rows();
    for (int row = 0; row < static_cast<int>(rows.size()); ++row) {
        const auto& track = rows[static_cast<std::size_t>(row)];
        if (track.album.empty() && track.artist.empty() && track.album_artist.empty()) {
            continue;
        }
        const auto key = tab.model->groupKey(row);
        if (const auto cached = covers_.cached(key)) {
            if (!cached->isNull() && !tab.model->hasArtwork(key)) {
                tab.model->setArtwork(key, *cached);
            }
            continue;
        }
        covers_.request(key, cover_of(engine, track.raw_path));
    }
}

QImage Workspace::coverFor(const LocalTrackRow& track, const EngineKey& engine_key) {
    if (track.album.empty() && track.artist.empty() && track.album_artist.empty()) {
        return {};
    }
    const auto key = LocalListModel::groupKeyOf(track);
    for (const auto& tab : list_tabs_) {
        if (tab->model->hasArtwork(key)) {
            return tab->model->artwork(key);
        }
    }
    if (const auto cached = covers_.cached(key)) {
        return *cached;
    }
    // Not in any list: fetched as a tab's would be, from the engine that has
    // the file.
    if (auto* catalogue = catalogueOf(engine_key)) {
        covers_.request(key, cover_of(std::shared_ptr<engine::Catalogue>{catalogue->openDeferred()},
                                      track.raw_path));
    }
    return {};
}

void Workspace::invalidateArtwork(const std::string& raw_path) {
    invalidateArtwork(std::set<std::string>{raw_path});
}

void Workspace::invalidateArtwork(const std::set<std::string>& raw_paths) {
    if (raw_paths.empty()) {
        return;
    }
    QSet<QString> keys;
    for (const auto& tab : list_tabs_) {
        const auto& rows = tab->model->rows();
        for (int row = 0; row < static_cast<int>(rows.size()); ++row) {
            if (raw_paths.contains(rows[static_cast<std::size_t>(row)].raw_path)) {
                keys.insert(tab->model->groupKey(row));
            }
        }
    }
    for (const auto& key : keys) {
        covers_.forget(key);
        for (const auto& tab : list_tabs_) {
            tab->model->setArtwork(key, {});
        }
    }
    for (const auto& tab : list_tabs_) {
        syncArtwork(*tab);
    }
}

void Workspace::coverLoaded(const QString& key, const QImage& image) {
    if (!image.isNull()) {
        for (const auto& tab : list_tabs_) {
            if (!tab->model->hasArtwork(key)) {
                tab->model->setArtwork(key, image);
            }
        }
        // Up Next and the header may have asked for it without a tab.
        if (up_next_local_model_ != nullptr) {
            for (int row = 0; row < up_next_local_model_->rowCount(); ++row) {
                if (up_next_local_model_->groupKey(row) == key) {
                    up_next_local_model_->setArtwork(key, image);
                    break;
                }
            }
        }
        view_->artworkLoaded(key);
    }
    // The cover a notification waits for: it goes now, with it.
    if (key == desktop_->desktop_cover_waiting_) {
        desktop_->desktop_cover_waiting_.clear();
        desktop_->publishDesktopState();
    }
}

} // namespace trackknife::bench
