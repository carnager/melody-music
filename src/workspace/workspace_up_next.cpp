// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/workspace.hpp"

#include "bench/bench_main_window_helpers.hpp"
#include "uicommon/list_persistence_service.hpp"
#include "workspace/workspace_view.hpp"

#include <algorithm>
#include <numeric>
#include <utility>
#include <vector>

namespace trackknife::bench {

void Workspace::enqueueLocalRequests(std::vector<LocalTrackRow> rows, int position,
                                     const EngineKey& engine) {
    const auto count = rows.size();
    // An ask is a file on one engine's machine, and a queue cannot
    // play files from two. Up Next is one engine's until it is empty again.
    const bool holding =
        !playback_.requests.pending().empty() || playback_.requests.active().has_value();
    if (holding && engine != up_next_engine_) {
        view_->showMessage(QStringLiteral("Up Next holds tracks from %1; finish or clear it "
                                          "before adding tracks from %2")
                               .arg(engineName(up_next_engine_), engineName(engine)),
                           6000);
        return;
    }
    if (!holding) {
        up_next_engine_ = engine;
        engine_requests_.reset();
    }
    // Each ask is an occurrence of its own: the same track asked
    // for twice plays twice, and playing it does not move the list, whose row
    // it was copied from. The engine holds these apart from the list; a copied
    // identity made both asks one entry, and the second never played.
    for (auto& row : rows) {
        row.entry_id = core::StableId::random();
    }
    if (!playback_.requests.insert(std::move(rows), position < 0
                                                        ? playback_.requests.pending().size()
                                                        : static_cast<std::size_t>(position))) {
        view_->showMessage(QStringLiteral("Up Next holds at most 500 tracks."), 5000);
        return;
    }
    view_->refreshUpNext();
    view_->showMessage(QStringLiteral("Added %1 to Up Next").arg(count), 3000);
}

// operation: remove, move up, move down, or drag to an insertion boundary.
void Workspace::editUpNextRows(std::vector<bool> selected, int operation, int destination) {
    const auto count = static_cast<int>(up_next_display_ids_.size());
    selected.resize(static_cast<std::size_t>(count), false);
    if (std::ranges::find(selected, true) == selected.end())
        return;
    std::vector<int> order(static_cast<std::size_t>(count));
    std::iota(order.begin(), order.end(), 0);
    if (operation == 1) {
        std::erase_if(order, [&](int row) { return selected[static_cast<std::size_t>(row)]; });
    } else if (operation == 2) {
        if (selected.front())
            return;
        for (int i = 1; i < count; ++i)
            if (selected[static_cast<std::size_t>(order[static_cast<std::size_t>(i)])] &&
                !selected[static_cast<std::size_t>(order[static_cast<std::size_t>(i - 1)])])
                std::swap(order[static_cast<std::size_t>(i)],
                          order[static_cast<std::size_t>(i - 1)]);
    } else if (operation == 3) {
        if (selected.back())
            return;
        for (int i = count - 2; i >= 0; --i)
            if (selected[static_cast<std::size_t>(order[static_cast<std::size_t>(i)])] &&
                !selected[static_cast<std::size_t>(order[static_cast<std::size_t>(i + 1)])])
                std::swap(order[static_cast<std::size_t>(i)],
                          order[static_cast<std::size_t>(i + 1)]);
    } else {
        destination = std::clamp(destination, 0, count);
        std::vector<int> moving;
        int before = 0;
        for (int i = 0; i < count; ++i)
            if (selected[static_cast<std::size_t>(i)]) {
                moving.push_back(i);
                if (i < destination)
                    ++before;
            }
        std::erase_if(order, [&](int row) { return selected[static_cast<std::size_t>(row)]; });
        order.insert(order.begin() + destination - before, moving.begin(), moving.end());
    }
    std::vector<std::uint64_t> ids;
    ids.reserve(order.size());
    for (const auto row : order)
        ids.push_back(up_next_display_ids_[static_cast<std::size_t>(row)]);
    if (ids == up_next_display_ids_)
        return;
    if (playback_.requests.retain(ids)) {
        view_->refreshUpNext();
    }
}

void Workspace::editUpNext(int operation, int row, int destination) {
    if (operation == 0)
        playback_.requests.clear();
    else {
        if (row < 0 || row >= static_cast<int>(playback_.requests.pending().size()))
            return;
        auto id = playback_.requests.pending()[static_cast<std::size_t>(row)].id;
        if (operation == 1)
            playback_.requests.remove(id);
        else {
            if (destination < 0)
                return;
            playback_.requests.move(id, static_cast<std::size_t>(destination));
        }
    }
    view_->refreshUpNext();
}

bool Workspace::syncUpNextModel() {
    bool replaced = false;
    if (up_next_local_revision_ != playback_.requests.revision()) {
        std::vector<LocalTrackRow> rows;
        for (const auto& entry : playback_.requests.pending())
            rows.push_back(entry.source);
        up_next_local_model_->replaceRows(std::move(rows));
        replaced = true;
        up_next_display_ids_.clear();
        for (const auto& entry : playback_.requests.pending())
            up_next_display_ids_.push_back(entry.id);
        up_next_local_revision_ = playback_.requests.revision();
    }
    // Covers as the lists have them, or fetched when no list does.
    for (int row = 0; row < up_next_local_model_->rowCount(); ++row) {
        const auto key = up_next_local_model_->groupKey(row);
        if (up_next_local_model_->hasArtwork(key)) {
            continue;
        }
        if (const auto cover = coverFor(up_next_local_model_->rows()[static_cast<std::size_t>(row)],
                                        up_next_engine_);
            !cover.isNull()) {
            up_next_local_model_->setArtwork(key, cover);
        }
    }
    // The engine decides what plays next, so it has to be told. Guarded on
    // the order actually changing, because this runs on every refresh.
    syncEngineRequests();
    return replaced;
}

void Workspace::playUpNextRow(const int row) {
    if (row < 0 || row >= static_cast<int>(playback_.requests.pending().size())) {
        return;
    }
    playback_.requests.move(playback_.requests.pending()[static_cast<std::size_t>(row)].id, 0);
    view_->refreshUpNext();
    // The engine plays asks before the list, so Next is this one.
    if (playingOnEngine()) {
        transport_->next();
    }
}

void Workspace::returnToList() {
    const bool asking = playback_.requests.active().has_value();
    playback_.requests.clear();
    view_->refreshUpNext();
    // With no asks left, the engine's Next returns to where it left off.
    if (asking && playingOnEngine()) {
        transport_->next();
    }
}

void Workspace::undoUpNext() {
    playback_.requests.undo();
    view_->refreshUpNext();
}

} // namespace trackknife::bench
