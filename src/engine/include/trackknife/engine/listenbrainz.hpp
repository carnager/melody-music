// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/result.hpp"
#include "trackknife/engine/catalogue.hpp"
#include "trackknife/engine/interruptible_pause.hpp"
#include "trackknife/engine/player.hpp"
#include "trackknife/engine/scrobbling.hpp"
#include "trackknife/protocol/dispatch.hpp"

#include <atomic>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace trackknife::engine {

// A ListenBrainz server, where playback happens: listens and "now playing"
// for what this engine plays, with or without a window open, and love for
// any client. Any server speaking ListenBrainz's API will do --
// listenbrainz.org, or one run at home.
//
// An account is the server's address and a user token; a client hands it
// over (listenbrainz.set_account), and the engine checks the token with the
// server before keeping it. It is kept in a file only its owner can read,
// and the token is never sent back out. Listens wait there, too, until the
// server takes them.
class ListenBrainz final {
  public:
    struct Status final {
        std::string user; // empty: no account
        std::string server;
        bool enabled{false};
        std::size_t pending{0};
        std::string message;
        // Only what this engine's library indexes is submitted.
        bool library_only{false};
    };

    ListenBrainz(Player& player, Catalogue& catalogue, std::filesystem::path state_file);
    ListenBrainz(const ListenBrainz&) = delete;
    ListenBrainz(ListenBrainz&&) = delete;
    ListenBrainz& operator=(const ListenBrainz&) = delete;
    ListenBrainz& operator=(ListenBrainz&&) = delete;
    ~ListenBrainz();

    // Samples the player and sends what is due, about once a second.
    void start();
    void stop();

    // The server's address -- its root, as https://api.listenbrainz.org --
    // and a user token, checked with the server first; blocks while it
    // answers. `library_only`, when given, is set with it.
    [[nodiscard]] core::Result<void> set_account(std::string server, std::string token,
                                                 std::optional<bool> library_only = {});
    // Whether only tracks in this engine's library are submitted -- not a
    // file played from elsewhere, nor a stream. Love is not affected.
    [[nodiscard]] core::Result<void> set_library_only(bool on);
    // Forgets the account: it and anything not yet sent are dropped.
    [[nodiscard]] core::Result<void> clear();
    [[nodiscard]] Status status() const;
    // Loves or takes back the love for a recording; with no artist and
    // title, the one playing. A recording is named to ListenBrainz by its
    // MusicBrainz id; without one, by artist and title, which a server
    // may refuse.
    [[nodiscard]] core::Result<void> love(std::optional<std::string> artist,
                                          std::optional<std::string> title,
                                          std::optional<std::string> recording_mbid, bool loved);

    // One round of what the worker does, at `now_ms` on a monotonic clock
    // and `wall_s` in Unix seconds: for tests, which cannot wait out a track.
    void tick(std::int64_t now_ms, std::int64_t wall_s);

  private:
    struct Account final {
        std::string server;
        std::string token;
        std::string user;
    };

    void load();
    [[nodiscard]] bool save_locked();
    void sample_locked(std::int64_t now_ms, std::int64_t wall_s);
    void flush(std::int64_t now_ms);

    std::filesystem::path state_file_;

    mutable std::mutex mutex_;
    std::optional<Account> account_;
    bool library_only_{false};
    std::deque<HeardListen> pending_;
    std::string message_;
    bool blocked_{false};     // the state file could not be read; never overwrite it
    bool auth_failed_{false}; // the token was refused; wait for a new one
    // The server refused a batch: listens go one by one until the outbox
    // is empty, so only the one it will not take is dropped.
    bool one_by_one_{false};
    ListenSampler sampler_;
    std::optional<HeardTrack> now_playing_;
    std::int64_t retry_at_ms_{0};
    int failures_{0};

    std::atomic_bool running_{false};
    InterruptiblePause pause_;
    std::thread worker_;
};

void register_listenbrainz_methods(protocol::Dispatcher& dispatcher, ListenBrainz& listenbrainz);

} // namespace trackknife::engine
