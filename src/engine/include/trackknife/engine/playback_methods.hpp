// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/engine/periodic_worker.hpp"

#include "trackknife/engine/job_registry.hpp"
#include "trackknife/engine/player.hpp"
#include "trackknife/protocol/dispatch.hpp"

#include <chrono>
#include <functional>

namespace trackknife::engine {

class Catalogue;
class Outputs;

// The player's state as a client sees it. Raw paths are base64, because a
// path is bytes and a JSON string must be valid UTF-8.
[[nodiscard]] protocol::Json to_json(const Player::State& state);

// A queue entry as it travels, and back. Shared with the engine's own store
// (playback_store): what the engine remembers between runs is the same entry
// the wire carries, and a second encoding of the same thing is a second thing
// to keep in step.
[[nodiscard]] protocol::Json to_json(const QueueEntry& entry);
[[nodiscard]] protocol::Json queue_json(const std::vector<QueueEntry>& entries);
// What plays together, as playback.links answers it and the queue is saved.
[[nodiscard]] protocol::Json links_json(const std::vector<std::vector<core::StableId>>& groups);
[[nodiscard]] std::vector<std::vector<core::StableId>> links_from_json(const protocol::Json& value);
[[nodiscard]] protocol::Json gain_settings_json(audio::ReplayGainMode mode,
                                                audio::ReplayGainPreamps preamps);
[[nodiscard]] core::Result<QueueEntry> queue_entry_from_json(const protocol::Json& value);
[[nodiscard]] protocol::Json to_json(const audio::PlaybackModes& modes);
[[nodiscard]] audio::PlaybackModes modes_from_json(const protocol::Json& value);

// Binds playback.*. The player must outlive the dispatcher; so must the
// catalogue, when one is given -- it formats queue and Up Next entries for a
// client that asks with a format. Without one, an entry is
// formatted from what it says of itself.
void register_playback_methods(protocol::Dispatcher& dispatcher, Player& player,
                               const Catalogue* catalogue = nullptr, Outputs* outputs = nullptr);

// Pushed state events, so a client learns a track changed without
// asking. The engine samples its own player and emits when something a client
// would render has changed.
//
// Position is deliberately excluded from that comparison: it changes
// continuously, and emitting on every tick would be a broadcast storm carrying
// nothing a client could not compute. A client wanting a live position asks
// for state, or interpolates from the last event.
class PlaybackWatcher final {
  public:
    PlaybackWatcher(Player& player, EventSink sink,
                    std::chrono::milliseconds interval = std::chrono::milliseconds{250});

    // Called on every tick after the player has advanced -- the list
    // continuation's chance to look. Set before start().
    void set_tick(std::function<void()> tick) { tick_ = std::move(tick); }

    void start();
    void stop() { worker_.stop(); }

  private:
    std::function<void()> tick_;
    Player* player_;
    EventSink sink_;
    std::chrono::milliseconds interval_;
    PeriodicWorker worker_;
};

} // namespace trackknife::engine
