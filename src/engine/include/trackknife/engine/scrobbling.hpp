// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/listen_accounting.hpp"
#include "trackknife/core/stable_id.hpp"
#include "trackknife/engine/catalogue.hpp"
#include "trackknife/engine/player.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace trackknife::engine {

// What is playing, as a scrobbling service is told it.
struct HeardTrack final {
    std::string artist;
    std::string title;
    std::string album;
    double duration{0.0};
    // The file is in this engine's library.
    bool in_library{false};
    // MusicBrainz identifiers from the library's tags; empty, or none, when
    // it has none. Only well-formed ones are kept: a service refuses a
    // listen for a malformed one.
    std::string recording_mbid;
    std::string release_mbid;
    std::vector<std::string> artist_mbids;
};

// A listen that counts: the track, and when it started (Unix seconds).
struct HeardListen final {
    HeardTrack track;
    std::int64_t started{0};
};

// The well-formed MusicBrainz identifiers (UUIDs) in a tag's value,
// lowercased, in their order -- a value may hold several, joined.
[[nodiscard]] std::vector<std::string> musicbrainz_ids(std::string_view value);

struct ListenTime {
    std::int64_t monotonic_ms;
    std::int64_t unix_seconds;
};

[[nodiscard]] ListenTime listen_time();

// What every scrobbling service is told of playback: the player sampled,
// about once a second, and what it heard. The rules for what counts as a
// listen are core::ListenAccounting. Not thread-safe: its owner holds its
// own lock around it.
class ListenSampler final {
  public:
    ListenSampler(Player& player, Catalogue& catalogue);

    // One look at the player at `now_ms` on a monotonic clock and `wall_s`
    // in Unix seconds. With `library_only`, a track the library does not
    // index is nothing playing.
    [[nodiscard]] std::optional<HeardListen> sample(std::int64_t now_ms, std::int64_t wall_s,
                                                    bool library_only);
    // Said once per playback, when the service can send again. A new
    // playback supersedes any announcement still waiting to go out.
    [[nodiscard]] std::optional<HeardTrack> take_now_playing();
    // The track playing now, if any -- for love.
    [[nodiscard]] std::optional<HeardTrack> playing();
    // Forgets the playback being followed: nothing heard is carried over.
    void reset();

  private:
    [[nodiscard]] std::optional<HeardTrack> playing_track(const Player::State& state);

    Player* player_;
    Catalogue* catalogue_;
    core::ListenAccounting listen_;
    std::optional<HeardTrack> listen_track_;
    std::optional<HeardTrack> now_playing_;
    std::int64_t started_{0};
    // The last entry's tags, so the library is not asked every second.
    core::StableId cached_entry_;
    std::optional<HeardTrack> cached_track_;
};

// Writes a scrobbler's state -- which holds its credentials -- private from
// the first byte, and whole or not at all.
[[nodiscard]] bool write_private_state(const std::filesystem::path& file, const std::string& text);

} // namespace trackknife::engine
