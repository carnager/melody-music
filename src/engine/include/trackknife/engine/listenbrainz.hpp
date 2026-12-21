// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/result.hpp"
#include "trackknife/engine/player.hpp"
#include "trackknife/engine/scrobbling.hpp"
#include "trackknife/protocol/dispatch.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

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
    using Status = ListenStatus;

    ListenBrainz(Player& player, Catalogue& catalogue, std::filesystem::path state_file);

    // Samples the player and sends what is due, about once a second.
    void add_player(const std::string& id, Player& player, Catalogue& catalogue) {
        outbox_.add_player(id, player, catalogue);
    }
    void start() { outbox_.start(); }
    void stop() { outbox_.stop(); }

    // The server's address -- its root, as https://api.listenbrainz.org --
    // and a user token, checked with the server first; blocks while it
    // answers. `library_only`, when given, is set with it.
    [[nodiscard]] core::Result<void> set_account(std::string server, std::string token,
                                                 std::optional<bool> library_only = {});
    // Whether only tracks in this engine's library are submitted -- not a
    // file played from elsewhere, nor a stream. Love is not affected.
    [[nodiscard]] core::Result<void> set_library_only(bool on) {
        return outbox_.set_library_only(on);
    }
    // Forgets the account: it and anything not yet sent are dropped.
    [[nodiscard]] core::Result<void> clear() {
        return outbox_.configure(std::nullopt, std::nullopt);
    }
    [[nodiscard]] Status status() const { return outbox_.status(); }
    // Loves or takes back the love for a recording; with no artist and
    // title, the one playing. A recording is named to ListenBrainz by its
    // MusicBrainz id; without one, by artist and title, which a server
    // may refuse.
    [[nodiscard]] core::Result<void> love(std::optional<std::string> artist,
                                          std::optional<std::string> title,
                                          std::optional<std::string> recording_mbid, bool loved,
                                          const std::string& playback = "main");

    // One round of what the worker does, at `now_ms` on a monotonic clock
    // and `wall_s` in Unix seconds: for tests, which cannot wait out a track.
    void tick(std::int64_t now_ms, std::int64_t wall_s) { outbox_.tick(now_ms, wall_s); }

  private:
    ListenOutbox<ListenBrainzAccount> outbox_;
};

void register_listenbrainz_methods(protocol::Dispatcher& dispatcher, ListenBrainz& listenbrainz);

} // namespace trackknife::engine
