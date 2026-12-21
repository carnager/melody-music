// SPDX-License-Identifier: GPL-3.0-only

#include "bench/engine_list_sync.hpp"
#include "trackknife/engine/catalogue.hpp"
#include "workspace/library_browser.hpp"
#include "workspace/output_choices.hpp"
#include "workspace/plugins.hpp"
#include "workspace/workspace.hpp"

#include "bench/bench_main_window_helpers.hpp"
#include "trackknife/formats/decoder.hpp"
#include "trackknife/metadata/document.hpp"
#include "workspace/workspace_view.hpp"

#include <QPointer>
#include <QSettings>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

namespace trackknife::bench {
std::vector<persistence::EngineListItem> Workspace::engineItemsOf(const ListTab& tab) {
    std::vector<persistence::EngineListItem> items;
    items.reserve(tab.model->rows().size());
    for (const auto& row : tab.model->rows()) {
        items.push_back({.entry_id = row.entry_id,
                         .raw_path = row.raw_path,
                         .logical_reference = row.logical_reference,
                         .segment = row.segment,
                         .source_selection = persistence::explicit_selection(row.selection),
                         .duration_ms = row.duration_ms,
                         .title = row.title,
                         .artist = row.artist,
                         .album = row.album,
                         .album_artist = row.album_artist,
                         .date = row.date,
                         .replay_gain = cueReplayGain(row)});
    }
    return items;
}

namespace {
// Not an engine's status: the one this window told to stop, until it has.
const QString stopping_status = QStringLiteral("stopping (asked)");
} // namespace

void Workspace::saveLocalPlaybackModes() {
    QSettings settings;
    settings.setValue(QStringLiteral("playback/local-repeat"), playback_.modes.repeat);
    settings.setValue(QStringLiteral("playback/local-random"), playback_.modes.random);
    settings.setValue(QStringLiteral("playback/local-album-random"), playback_.modes.album_random);
    settings.setValue(QStringLiteral("playback/local-single"),
                      static_cast<int>(playback_.modes.single));
    settings.setValue(QStringLiteral("playback/local-consume"),
                      static_cast<int>(playback_.modes.consume));
    settings.setValue(QStringLiteral("playback/local-replaygain"), local_replaygain_);
    settings.setValue(QStringLiteral("playback/rg-preamp-with"), local_rg_preamp_with_);
    settings.setValue(QStringLiteral("playback/rg-preamp-without"), local_rg_preamp_without_);
}

// As they were left, for the window: read once, when the workspace is
// made, before any engine is reached.
void Workspace::loadLocalPlaybackModes() {
    const QSettings settings;
    playback_.modes.repeat =
        settings.value(QStringLiteral("playback/local-repeat"), false).toBool();
    playback_.modes.random =
        settings.value(QStringLiteral("playback/local-random"), false).toBool();
    playback_.modes.album_random =
        settings.value(QStringLiteral("playback/local-album-random"), false).toBool();
    if (playback_.modes.album_random) {
        playback_.modes.random = false;
    }
    playback_.modes.single = audio::mode_state_from_int(
        settings.value(QStringLiteral("playback/local-single"), 0).toInt());
    playback_.modes.consume = audio::mode_state_from_int(
        settings.value(QStringLiteral("playback/local-consume"), 0).toInt());
    local_replaygain_ =
        settings.value(QStringLiteral("playback/local-replaygain"), QStringLiteral("off"))
            .toString();
    if (local_replaygain_ != QStringLiteral("track") &&
        local_replaygain_ != QStringLiteral("album") &&
        local_replaygain_ != QStringLiteral("auto")) {
        local_replaygain_ = QStringLiteral("off");
    }
    const auto preamp_limit = static_cast<double>(audio::maximum_replay_gain_preamp_db);
    local_rg_preamp_with_ =
        std::clamp(settings.value(QStringLiteral("playback/rg-preamp-with"), 0.0).toDouble(),
                   -preamp_limit, preamp_limit);
    local_rg_preamp_without_ =
        std::clamp(settings.value(QStringLiteral("playback/rg-preamp-without"), 0.0).toDouble(),
                   -preamp_limit, preamp_limit);
}

audio::ReplayGainMode Workspace::resolvedReplayGain() const {
    // "Auto" is this window's policy about its own shuffle, so it resolves
    // here whichever player is listening.
    if (local_replaygain_ == QStringLiteral("track") ||
        (local_replaygain_ == QStringLiteral("auto") && playback_.modes.random)) {
        return audio::ReplayGainMode::track;
    }
    if (local_replaygain_ == QStringLiteral("album") ||
        local_replaygain_ == QStringLiteral("auto")) {
        return audio::ReplayGainMode::album;
    }
    return audio::ReplayGainMode::off;
}

void Workspace::syncReplayGain() {
    // An engine keeps each output's ReplayGain. Set here, it is
    // the playing one's -- never every engine this window reaches, which
    // overwrote what other outputs, and other clients, had set.
    const auto mode = resolvedReplayGain();
    const audio::ReplayGainPreamps preamps{
        .with_gain_db = static_cast<float>(local_rg_preamp_with_),
        .without_gain_db = static_cast<float>(local_rg_preamp_without_),
    };
    if (playingOnEngine()) {
        if (auto* playing = linkOf(transport_);
            playing != nullptr && playing->playback != nullptr && playing->playback->active()) {
            playing->playback->setReplayGain(mode, preamps);
            // What it reports next is the answer to this, not news.
            engine_replay_gain_ = mode;
        }
    }
}

void Workspace::applyLocalPlaybackModes() {
    saveLocalPlaybackModes();
    if (playingOnEngine()) {
        // The engine decides what plays next, so the modes are its business.
        transport_->setModes(playback_.modes);
    }
    // ReplayGain goes with the modes only where this window's "auto" makes
    // it follow shuffling, and the playing output plays otherwise. Anything
    // else -- a connection made, the window started -- sends none: the
    // output keeps its own.
    if (local_replaygain_ == QStringLiteral("auto") && engine_replay_gain_ &&
        *engine_replay_gain_ != resolvedReplayGain()) {
        syncReplayGain();
    }
    view_->refreshLocalPlaybackControls();
}

void Workspace::syncEngineQueue() {
    if (!playingOnEngine()) {
        return;
    }
    auto* tab = tabForDocument(playback_.anchors.document);
    if (tab == nullptr) {
        return;
    }
    if (tab->queue_playback.empty()) {
        // One revision-checked edit updates every speaker following this
        // playlist. A failed edit must never turn into a queue replacement.
        list_sync_->sendNow(tab->document, [](bool) {});
        return;
    }
    const auto& rows = tab->model->rows();
    auto stated = EnginePlayback::queuePrints(rows);
    if (engine_queue_ == stated) {
        return;
    }
    ++engine_queue_asked_;
    if (auto before = std::exchange(engine_queue_, std::move(stated))) {
        transport_->editQueue(*before, rows, {});
    } else {
        transport_->replaceQueue(rows);
    }
}

ListTab* Workspace::listHoldingEntry(const EngineKey& engine, const core::StableId& entry) const {
    for (const auto& tab : list_tabs_) {
        if (tab->queue_playback.empty() && EngineKey::of(tab->document) == engine &&
            tab->model->rowOfEntry(entry, -1) >= 0) {
            return tab.get();
        }
    }
    return nullptr;
}

void Workspace::reattachToEngine() {
    const auto* engine = linkOf(transport_);
    if (!lists_restored_ || !playingOnEngine() || !engine) {
        return;
    }
    const auto state = transport_->state();
    if (!state.list.isEmpty()) {
        attachSharedList(state.list, true);
        return;
    }
    const auto playing = core::StableId::parse(state.entry.toStdString());
    if (!playing) {
        return;
    }
    if (auto* tab = listHoldingEntry(engine->key, *playing)) {
        adoptEngineRow(*tab, tab->model->rowOfEntry(*playing, -1), *playing, true);
        return;
    }
    // A temporary view can have changed while we controlled another speaker.
    engine_entry_ = state.entry;
    engine_queue_revision_ = state.queue_revision;
    adoptEngineQueue(true);
}

void Workspace::attachSharedList(const QString& id, const bool reveal) {
    auto* player = transport_;
    const auto* engine = linkOf(player);
    if (!engine || !lists_restored_) {
        return;
    }
    const auto state = player->state();
    engine_queue_revision_ = state.queue_revision;
    engine_entry_ = state.entry;
    const auto asked = ++engine_queue_asked_;
    const auto attach = [this, reveal](ListTab& tab) {
        if (auto* previous = tabForDocument(playback_.anchors.document);
            previous && previous != &tab) {
            previous->model->setCurrentSource({}, -1);
        }
        playback_.anchors = {};
        playback_.anchors.document = tab.document.id;
        playback_.row = -1;
        engine_queue_.reset();
        const auto entry = core::StableId::parse(transport_->state().entry.toStdString());
        if (entry) {
            if (const int row = tab.model->rowOfEntry(*entry, -1); row >= 0) {
                adoptEngineRow(tab, row, *entry, reveal);
                return;
            }
        }
        activatePlayingList(tab);
        if (reveal) {
            view_->showList(tab);
        }
    };
    if (auto* open = tabForDocument(id); open && open->view) {
        attach(*open);
        return;
    }
    // A controller opens the actual playlist, including its identity and revision.
    // An answer to a previous speaker selection cannot take the tab back.
    player->request(QStringLiteral("list.get"), protocol::Json{{"id", id.toStdString()}},
                    [this, window = QPointer{this}, player, key = engine->key, id, asked,
                     attach](const core::Result<protocol::Json>& answer) {
                        if (!window || asked != engine_queue_asked_ || player != transport_ ||
                            player->state().list != id) {
                            return;
                        }
                        if (!answer || answer->value("id", std::string{}) != id.toStdString()) {
                            // A stream or a queue left playing after its playlist was deleted.
                            adoptEngineQueue(true);
                            return;
                        }
                        auto* open = tabForDocument(id);
                        if (!open) {
                            if (auto document = list_sync_->opened(*answer, key)) {
                                open = addList(std::move(*document), false);
                                if (open) {
                                    describeEngineRows(*open);
                                    schedulePersist();
                                }
                            }
                        }
                        if (open && open->view) {
                            attach(*open);
                        }
                    });
}

void Workspace::adoptEngineQueue(const bool jump) {
    const auto asked = ++engine_queue_asked_;
    const QPointer<Workspace> window{this};
    auto* playback = transport_;
    playback->queueEntries(
        [window, asked, playback, jump](std::vector<LocalTrackRow> held, const std::string& list) {
            if (window && asked == window->engine_queue_asked_ && playback == window->transport_) {
                window->adoptEngineQueue(std::move(held), list, jump);
            }
        });
}

void Workspace::adoptEngineQueue(std::vector<LocalTrackRow> held, const std::string& list,
                                 const bool jump) {
    auto* previous = tabForDocument(playback_.anchors.document);
    const auto* engine = linkOf(transport_);
    if (!engine || held.empty() || (!previous && !jump)) {
        return;
    }
    const auto state = transport_->state();
    const auto playing = core::StableId::parse(state.entry.toStdString());
    if (jump && !playing) {
        return;
    }
    // A different list may have started elsewhere. Never pour its tracks into
    // the previous playlist, even if both have the same number of rows.
    auto* tab = playing ? listHoldingEntry(engine->key, *playing) : nullptr;
    if (!tab && !list.empty()) {
        if (auto id = core::StableId::parse(list)) {
            auto* open = tabForDocument(*id);
            if (open && EngineKey::of(open->document) == engine->key &&
                open->queue_playback.empty()) {
                tab = open;
            }
        }
    }
    if (!tab && previous && list.empty() && previous->queue_playback.empty() &&
        std::ranges::any_of(held, [previous](const auto& row) {
            return previous->model->rowOfEntry(row.entry_id, -1) >= 0;
        })) {
        tab = previous;
    }
    if (!tab) {
        tab = playingTab(engine->key);
    }
    if (!tab) {
        return;
    }
    const bool reveal = jump || (tab != previous && previous == view_->currentList());
    if (tab != previous) {
        if (previous) {
            previous->model->setCurrentSource({}, -1);
        }
        engine_queue_.reset();
        playback_.anchors = {};
        playback_.anchors.document = tab->document.id;
        playback_.row = -1;
    }
    // A regular playlist we just switched to has its own edits and sync.
    if (tab == previous || !tab->queue_playback.empty()) {
        mergeQueueRows(*tab, std::move(held));
    }
    const auto row = playing ? tab->model->rowOfEntry(*playing, -1) : -1;
    if (row >= 0) {
        adoptEngineRow(*tab, row, *playing, reveal);
    } else if (tab != previous) {
        activatePlayingList(*tab);
        if (reveal) {
            view_->showList(*tab);
        }
    }
}

void Workspace::mergeQueueRows(ListTab& tab, std::vector<LocalTrackRow> held) {
    // Merged rather than replaced: the engine's entries are paths and tags it
    // was given, while these rows carry everything this window has read from
    // the files. Replacing them would throw that away and show a list of
    // filenames.
    std::vector<LocalTrackRow> merged;
    merged.reserve(held.size());
    const auto& existing = tab.model->rows();
    for (auto& entry : held) {
        const auto row = tab.model->rowOfEntry(entry.entry_id, -1);
        if (row >= 0) {
            merged.push_back(existing[static_cast<std::size_t>(row)]);
            continue;
        }
        auto fresh = std::move(entry);
        if (fresh.title.empty()) {
            fresh.title =
                core::display_raw_path(fresh.raw_path.substr(fresh.raw_path.find_last_of('/') + 1));
        }
        merged.push_back(std::move(fresh));
    }
    auto stated = EnginePlayback::queuePrints(merged);
    if (engine_queue_ == stated) {
        return;
    }
    engine_queue_ = std::move(stated);
    if (*engine_queue_ == EnginePlayback::queuePrints(existing)) {
        return;
    }
    tab.model->replaceRows(std::move(merged), true);
    enqueueUnprobedRows(tab);
    takeEngineChange(tab);
}

void Workspace::activatePlayingList(ListTab& tab) {
    setActiveLocalList(document_text(tab.document.id));
    if (!tab.queue_playback.empty()) {
        return;
    }
    // Only the temporary tab for this queue is superseded. Other speakers
    // can still be playing through the same engine.
    const auto playback = transport_->playbackId();
    const auto engine = EngineKey::of(tab.document);
    const auto old = std::ranges::find_if(list_tabs_, [&](const auto& candidate) {
        return candidate->queue_playback == playback &&
               EngineKey::of(candidate->document) == engine;
    });
    if (old != list_tabs_.end()) {
        closeList(**old);
    }
}

void Workspace::adoptEngineRow(ListTab& tab, const int row, const core::StableId& entry,
                               const bool jump) {
    playback_.anchors.document = tab.document.id;
    playback_.anchors.current = entry;
    playback_.row = row;
    engine_entry_ = QString::fromStdString(entry.to_string());
    tab.model->setCurrentSource(tab.model->source(row), row);
    activatePlayingList(tab);
    view_->refreshTransport();
    if (jump) {
        view_->refreshPlaybackCursor(true);
    }
}

void Workspace::followPlayback(EnginePlayback* playback, const bool stop_other) {
    if (playback == nullptr || playback == transport_) {
        return;
    }
    // One engine plays at a time. Starting on one stops the other,
    // in that order, so an output agent the two share is released first.
    bool stopping = false;
    if (stop_other && transport_ != nullptr && transport_->active() &&
        transport_->state().status != QStringLiteral("stopped")) {
        transport_->stop();
        stopping = true;
    }
    if (auto* tab = tabForDocument(playback_.anchors.document); tab != nullptr) {
        tab->model->setCurrentSource({}, -1);
    }
    // The engine left behind is known: a report of it playing that arrives
    // after this -- it was started a moment ago -- is not a start elsewhere.
    if (transport_ != nullptr) {
        rememberEngineState(transport_);
        if (auto* left = linkOf(transport_); left != nullptr) {
            left->seen.status = stopping ? stopping_status : QStringLiteral("playing");
        }
    }
    transport_ = playback;
    resetPlaybackTracking();
    view_->refreshTransport();
    // The modes and ReplayGain are offered by the engine that plays: drawn
    // for this one, not left as they were drawn for the last -- or for none,
    // before any was connected, which left them greyed out.
    view_->refreshLocalPlaybackControls();
}

void Workspace::resetPlaybackTracking() {
    // The new player may have no current track to replace the old tab's marker.
    ++engine_queue_asked_;
    setActiveLocalList({});
    playback_.anchors = {};
    playback_.row = -1;
    engine_entry_.clear();
    engine_queue_.reset();
    engine_requests_.reset();
    engine_replay_gain_.reset();
    engine_consumed_.clear();
    engine_queue_revision_ = 0;
    engine_requests_revision_.reset();
}

void Workspace::rememberEngineState(EnginePlayback* playback) {
    auto* engine = linkOf(playback);
    if (engine == nullptr) {
        return;
    }
    const auto state = playback->state();
    auto& seen = engine->seen;
    seen = SeenEngine{
        .status = state.status, .entry = state.entry, .queue_revision = state.queue_revision};
}

void Workspace::followIfStartedElsewhere(EnginePlayback* playback) {
    auto* engine = linkOf(playback);
    if (engine == nullptr || !playback->active()) {
        return;
    }
    const auto state = playback->state();
    QHash<QString, QStringList> speakers;
    for (const auto& output : state.outputs) {
        if (!output.list.empty() && output.status != "stopped") {
            speakers[QString::fromStdString(output.list)].append(outputs_->outputLabel(output));
        }
    }
    if (speakers != engine->speakers_by_list) {
        engine->speakers_by_list = std::move(speakers);
        for (const auto& tab : list_tabs_) {
            if (EngineKey::of(tab->document) == engine->key) {
                view_->refreshTabChrome(*tab);
            }
        }
    }
    refreshPlayingTabs(engine->key, state);
    auto& seen = engine->seen;
    // Started: playing where it was not, or on another entry of a queue
    // someone changed -- replaced, as a picker does. Moving on to the next
    // track of the same queue is not, or two engines playing at once would
    // take the window back and forth with every track.
    const bool playing = state.status == QStringLiteral("playing");
    // Told to stop by this window, it is not started elsewhere until it has
    // stopped: its reports on the way -- still playing, its queue already
    // emptied -- are the stop, not a start.
    if (seen.status == stopping_status && state.status != QStringLiteral("stopped")) {
        seen.entry = state.entry;
        seen.queue_revision = state.queue_revision;
        return;
    }
    // And playing nothing it can name is nothing to follow.
    const bool started =
        playing && !state.entry.isEmpty() &&
        (seen.status != QStringLiteral("playing") ||
         (seen.entry != state.entry && seen.queue_revision != state.queue_revision));
    seen = SeenEngine{
        .status = state.status, .entry = state.entry, .queue_revision = state.queue_revision};
    if (!started || playback == transport_) {
        return;
    }
    // Where the music is, as the window's own play would have done: the
    // list the entry came from if one is open, else the engine's queue as a
    // list of its own.
    followPlayback(playback, false);
    reattachToEngine();
}

bool Workspace::playingOnEngine() const {
    // Ownership, not visibility: whether an engine is connected, never which
    // tab is on screen. Deciding it from the visible tab once let the local
    // refresh see an idle player and wipe the anchors the engine was playing
    // from.
    return transport_ != nullptr && transport_->active();
}

int Workspace::resolvePlaybackRow(const ListTab* tab) const {
    if (tab == nullptr) {
        return -1;
    }
    return playback_.resolveRow(*tab->model);
}

void Workspace::playRow(ListTab& tab, const int row) {
    // A tab plays on the engine whose files it lists.
    auto* target = playbackOf(EngineKey::of(tab.document));
    if (target == nullptr || !target->active()) {
        view_->showMessage(!EngineKey::of(tab.document).isLocal()
                               ? QStringLiteral("Nothing can play: the remote engine is "
                                                "not connected")
                               : QStringLiteral("Nothing can play: this computer's engine "
                                                "is not running"),
                           5'000);
        return;
    }
    followPlayback(target);
    const auto& rows = tab.model->rows();
    if (row < 0 || static_cast<std::size_t>(row) >= rows.size()) {
        return;
    }
    // Starting another speaker's temporary list copies the music to this
    // player. The original view still belongs to the other speaker.
    if (!tab.queue_playback.empty() && tab.queue_playback != target->playbackId()) {
        auto* destination = playingTab(EngineKey::of(tab.document));
        destination->model->replaceRows(rows, true);
        view_->showList(*destination);
        playRow(*destination, row);
        return;
    }
    // The engine owns the queue, so it plays the whole list rather than one
    // track: skipping, shuffling and gapless are its decisions, and it cannot
    // make them from a single entry. The list is on the engine
    // already, so it is named, not sent -- once the edits the engine has not
    // had yet have reached it.
    const auto id = tab.document.id;
    const auto entry = rows[static_cast<std::size_t>(row)].entry_id;
    const QPointer<EnginePlayback> playback{target};
    ++engine_queue_asked_;
    if (playback_.anchors.document != tab.document.id) {
        engine_queue_.reset();
        if (auto* previous = tabForDocument(playback_.anchors.document); previous != nullptr) {
            previous->model->setCurrentSource({}, -1);
        }
    }
    playback_.anchors.document = tab.document.id;
    playback_.anchors.current = rows[static_cast<std::size_t>(row)].entry_id;
    playback_.row = row;
    activatePlayingList(tab);
    tab.model->setCurrentSource(tab.model->source(row), row);
    if (tab.queue_playback.empty()) {
        list_sync_->sendNow(tab.document, [this, id, entry, playback,
                                           target_id = target->playbackId()](bool ready) {
            if (!playback || playback != transport_ || playback->playbackId() != target_id ||
                !tabForDocument(id) || playback_.anchors.document != id ||
                playback_.anchors.current != entry) {
                return;
            }
            if (ready) {
                playback->playList(document_text(id), entry);
            } else {
                view_->showMessage(tr("Could not sync this playlist for playback."), 5'000);
            }
        });
    } else {
        playback->play(rows, entry);
    }
}

void Workspace::togglePlayPause() {
    if (!playingOnEngine()) {
        return;
    }
    if (transport_->state().status == QStringLiteral("playing")) {
        transport_->pause();
    } else {
        transport_->resume();
    }
}

void Workspace::seekToMs(const qint64 position_ms) {
    if (playingOnEngine()) {
        transport_->seek(position_ms);
    }
}

const LocalTrackRow* Workspace::playingRow(const QString& entry) {
    const auto identity = core::StableId::parse(entry.toStdString());
    if (!identity) {
        return nullptr;
    }
    const auto in = [&identity](const std::vector<LocalTrackRow>& rows) -> const LocalTrackRow* {
        const auto found = std::ranges::find(rows, *identity, &LocalTrackRow::entry_id);
        return found != rows.end() ? &*found : nullptr;
    };
    // The list it was played from, first: the header reads as the row does.
    if (auto* tab = tabForDocument(playback_.anchors.document); tab != nullptr) {
        const auto& rows = tab->model->rows();
        if (const auto& hint = playing_row_hint_;
            hint && hint->entry == *identity && hint->document == tab->document.id &&
            hint->row < rows.size() && rows[hint->row].entry_id == *identity) {
            return &rows[hint->row];
        }
        if (const auto* row = in(rows)) {
            playing_row_hint_ = PlayingRowHint{.entry = *identity,
                                               .document = tab->document.id,
                                               .row = static_cast<std::size_t>(row - rows.data())};
            return row;
        }
    }
    // Up Next: an ask is often from another list, the library or a search,
    // and it leaves Up Next as it starts -- so the one playing is looked for
    // there as well as among those waiting.
    if (const auto& active = playback_.requests.active();
        active && active->source.entry_id == *identity) {
        return &active->source;
    }
    for (const auto& waiting : playback_.requests.pending()) {
        if (waiting.source.entry_id == *identity) {
            return &waiting.source;
        }
    }
    for (const auto& tab : list_tabs_) {
        if (const auto* row = in(tab->model->rows())) {
            return row;
        }
    }
    return nullptr;
}

EngineLink* Workspace::linkOf(const EnginePlayback* playback) const {
    if (playback == nullptr) {
        return nullptr;
    }
    const auto found =
        std::ranges::find(engines_, playback, [](const auto& each) { return each->playback; });
    return found != engines_.end() ? found->get() : nullptr;
}

ListTab* Workspace::remoteQueueTab() {
    auto* remote = remoteEngine();
    return remote != nullptr ? engineTab(*remote) : nullptr;
}

// A playback ID stays with the music when two speakers swap queues. Titles
// are only labels, including when a user has chosen the very same title.
void Workspace::refreshPlayingTabs(const EngineKey& engine, const EnginePlayback::State& state) {
    for (const auto& tab : list_tabs_) {
        if (tab->queue_playback.empty() || EngineKey::of(tab->document) != engine) {
            continue;
        }
        const auto output = std::ranges::find(state.outputs, tab->queue_playback,
                                              &EnginePlayback::State::Output::playback);
        if (output == state.outputs.end()) {
            continue;
        }
        const auto name = utf8Bytes(tr("Playing on %1").arg(outputs_->outputLabel(*output)));
        if (tab->document.name != name) {
            tab->document.name = name;
            view_->refreshTabChrome(*tab);
        }
    }
}

ListTab* Workspace::playingTab(const EngineKey& engine) {
    auto* playback = playbackOf(engine);
    if (!playback) {
        return nullptr;
    }
    const auto id = playback->playbackId();
    for (const auto& tab : list_tabs_) {
        if (tab->queue_playback == id && EngineKey::of(tab->document) == engine) {
            return tab.get();
        }
    }
    auto* tab =
        addScratchList(utf8Bytes(tr("Playing on %1").arg(engineName(engine))), engine, false);
    tab->queue_playback = id;
    refreshPlayingTabs(engine, playback->state());
    return tab;
}

ListTab* Workspace::engineTab(EngineLink& engine) {
    // Its own, by its key: a list of an engine the address led to before
    // is not its tab.
    for (const auto& tab : list_tabs_) {
        if (tab->queue_playback.empty() && EngineKey::of(tab->document) == engine.key) {
            return tab.get();
        }
    }
    if (engine.catalogue == nullptr) {
        return nullptr;
    }
    // Opened on first connection, named after the engine so it reads as a
    // place rather than a list.
    auto* tab = addScratchList(utf8Bytes(engine.catalogue->name()), engine.key, false);
    schedulePersist();
    return tab;
}

std::optional<QFuture<Workspace::LyricsAnswer>>
Workspace::lyricsOfPlaying(const EnginePlayback::State& state) {
    if (!playingOnEngine() || state.entry.isEmpty()) {
        return std::nullopt;
    }
    const auto* link = linkOf(transport_);
    auto* source = link != nullptr ? catalogueOf(link->key) : nullptr;
    if (source == nullptr) {
        return std::nullopt;
    }
    // The row's bytes where a list has it; the state's path is text.
    const auto* track = playingRow(state.entry);
    auto raw_path = track != nullptr ? track->raw_path : state.path.toLocal8Bit().toStdString();
    if (raw_path.empty()) {
        return std::nullopt;
    }
    auto catalogue = source->openDeferred();
    return QtConcurrent::run([catalogue = std::move(catalogue), raw_path = std::move(raw_path)] {
        return catalogue->lyrics(raw_path);
    });
}

PluginEngine Workspace::pluginEngine(const EngineLink& source) const {
    return {.name = engineName(source.key),
            .address = source.key.isLocal() ? QString{} : source.setting.address,
            .here = source.key.isLocal()};
}

PluginLibrary Workspace::pluginLibrary(const EngineKey& engine) const {
    const auto* source = link(engine);
    if (source == nullptr) {
        return {.engine = {.name = engineName(engine), .address = {}}, .music_folders = {}};
    }
    PluginLibrary library{.engine = pluginEngine(*source), .music_folders = {}};
    if (source->browser) {
        library.music_folders = source->browser->rootPaths();
    }
    if (source->catalogue != nullptr) {
        library.engine.name = source->catalogue->name();
    }
    return library;
}

std::optional<QFuture<PluginPanelLibrary>> Workspace::pluginLibraryOf(const std::string& raw_path,
                                                                      const std::string& artist,
                                                                      const bool artist_albums) {
    const auto* link = linkOf(transport_);
    auto* source = link != nullptr ? catalogueOf(link->key) : nullptr;
    if (!playingOnEngine() || source == nullptr || raw_path.empty()) {
        return std::nullopt;
    }
    auto catalogue = source->openDeferred();
    // The artist's albums are the library's, wherever the file plays.
    std::shared_ptr<engine::Catalogue> library;
    std::vector<std::string> folders;
    if (const auto* holder = this->link(libraryKey()); artist_albums && holder != nullptr) {
        if (auto* held = catalogueOf(holder->key)) {
            library = held->openDeferred();
        }
        if (holder->browser) {
            folders = holder->browser->rootPaths();
        }
    }
    return QtConcurrent::run([catalogue = std::move(catalogue), library = std::move(library),
                              folders = std::move(folders), raw_path, artist] {
        // As many as an artist has, and not a whole library's "Various
        // Artists" read for a panel.
        constexpr std::size_t most_tracks = 2'000;
        const auto tagsOf = [](persistence::LibraryTrackSnapshot& snapshot) {
            PluginTags tags;
            for (auto& [name, values] : snapshot.facts.fields) {
                auto& kept = tags[name];
                for (auto& value : values) {
                    kept.push_back(std::move(value.first));
                }
            }
            return tags;
        };
        PluginPanelLibrary told;
        if (auto playing = catalogue->cached_tracks({raw_path}); playing && !playing->empty()) {
            told.tags = tagsOf(playing->front());
        }
        if (!library) {
            return told;
        }
        // A file the library does not have is still of an artist it may.
        auto query = pluginArtistQuery(told.tags);
        if (query.isEmpty() && !artist.empty()) {
            query = pluginArtistQuery(PluginTags{{"albumartist", {artist}}});
        }
        if (query.isEmpty()) {
            told.artist_tracks.emplace();
            return told;
        }
        const auto compiled = query::compile_tkq(query.toStdString());
        if (!compiled) {
            return told;
        }
        auto paths = library->filter_paths(*compiled);
        if (!paths) {
            return told;
        }
        if (paths->size() > most_tracks) {
            paths->resize(most_tracks);
        }
        auto tracks = library->cached_tracks(*paths);
        if (!tracks) {
            return told;
        }
        told.artist_tracks.emplace();
        told.artist_folders = folders;
        for (auto& track : *tracks) {
            told.artist_tracks->push_back(
                PluginLibraryTrack{.path = track.raw_path, .tags = tagsOf(track)});
        }
        return told;
    });
}

} // namespace trackknife::bench
