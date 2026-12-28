// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/workspace.hpp"

#include "workspace/workspace_view.hpp"

#include <QPointer>

#include <algorithm>
#include <unordered_map>
#include <utility>
#include <vector>

namespace trackknife::bench {

namespace {

std::vector<core::StableId> requestOrder(const audio::RequestQueue<LocalTrackRow>& requests) {
    std::vector<core::StableId> order;
    order.reserve(requests.pending().size());
    for (const auto& entry : requests.pending()) {
        order.push_back(entry.source.entry_id);
    }
    return order;
}

} // namespace

void Workspace::syncEngineRequests(const bool files_moved) {
    // Hear what the engine kept before sending anything. A nonempty
    // queue can only go to the engine that owns its paths.
    const auto* playing = linkOf(transport_);
    if (!engine_requests_ || !playingOnEngine() || !playing ||
        (playing->key != up_next_engine_ && !playback_.requests.pending().empty())) {
        return;
    }
    auto order = requestOrder(playback_.requests);
    if (files_moved || order != *engine_requests_) {
        engine_requests_ = std::move(order);
        transport_->setRequests(playback_.requests);
    }
}

void Workspace::leaveEngineRequests() {
    // Only what that engine has: tracks it was not sent yet are kept, or
    // they would be nowhere.
    const auto* left = linkOf(transport_);
    if (left != nullptr && left->key == up_next_engine_ && engine_requests_ &&
        *engine_requests_ == requestOrder(playback_.requests)) {
        playback_.requests.replace({});
    }
    // And the one it was playing is not what plays now.
    playback_.requests.finished();
}

void Workspace::adoptEngineRequests() {
    const auto* playing = linkOf(transport_);
    if (!transport_ || !playing) {
        return;
    }
    const QPointer self{this};
    const QPointer asked{transport_};
    const auto received = [self, asked, key = playing->key](core::Result<protocol::Json> answer) {
        if (!self || !answer || asked != self->transport_) {
            return;
        }
        const auto entries = answer->find("entries");
        if (entries == answer->end() || !entries->is_array() ||
            (!entries->empty() && !entries->front().is_object())) {
            return;
        }
        std::vector<LocalTrackRow> rows;
        std::vector<core::StableId> order;
        order.reserve(entries->size());
        rows.reserve(entries->size());
        for (const auto& entry : *entries) {
            if (auto row = EnginePlayback::rowOfEntry(entry)) {
                order.push_back(row->entry_id);
                rows.push_back(std::move(*row));
            }
        }
        auto& requests = self->playback_.requests;
        const bool first = !self->engine_requests_;
        self->engine_requests_ = std::move(order);
        if (*self->engine_requests_ == requestOrder(requests)) {
            return;
        }
        // On the first empty reply, send any tracks queued while connecting.
        // A later one means another client cleared the queue.
        if (first && rows.empty()) {
            self->syncEngineRequests();
            return;
        }
        if (!rows.empty()) {
            self->up_next_engine_ = key;
            // Keep the richer rows already known here, by occurrence.
            std::unordered_map<core::StableId, const LocalTrackRow*> known;
            for (const auto& held : requests.pending()) {
                known.emplace(held.source.entry_id, &held.source);
            }
            for (auto& row : rows) {
                if (const auto it = known.find(row.entry_id); it != known.end()) {
                    row = *it->second;
                }
            }
        }
        requests.replace(std::move(rows));
        self->view_->refreshUpNext();
    };
    transport_->request(QStringLiteral("playback.requests"), protocol::Json{{"details", true}},
                        received);
}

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
    requestsChanged();
    view_->showMessage(QStringLiteral("Added %1 to Up Next").arg(count), 3000);
}

// Send an edit before a following Next command. Selecting or showing
// rows in the panel never sends a request to the engine.
void Workspace::requestsChanged() {
    syncEngineRequests();
    view_->refreshUpNext();
}

void Workspace::clearUpNext() {
    playback_.requests.clear();
    requestsChanged();
}

void Workspace::editUpNext(const std::uint64_t displayed, const audio::RequestEdit action,
                           const std::vector<bool>& selected, const int destination) {
    if (playback_.requests.edit(displayed, action, selected, destination)) {
        requestsChanged();
    }
}

void Workspace::playUpNextRow(const int row) {
    if (row < 0 || row >= static_cast<int>(playback_.requests.pending().size())) {
        return;
    }
    playback_.requests.move(playback_.requests.pending()[static_cast<std::size_t>(row)].id, 0);
    requestsChanged();
    // The engine plays asks before the list, so Next is this one.
    if (playingOnEngine()) {
        transport_->next();
    }
}

void Workspace::returnToList() {
    const bool asking = playback_.requests.active().has_value();
    clearUpNext();
    // With no asks left, the engine's Next returns to where it left off.
    if (asking && playingOnEngine()) {
        transport_->next();
    }
}

void Workspace::undoUpNext() {
    if (playback_.requests.undo()) {
        requestsChanged();
    }
}

} // namespace trackknife::bench
