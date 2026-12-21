// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/listen_accounting.hpp"
#include "trackknife/core/stable_id.hpp"
#include "trackknife/engine/periodic_worker.hpp"
#include "trackknife/engine/player.hpp"

#include <concepts>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace trackknife::engine {

class Catalogue;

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

struct LastFmSession final {
    std::string api_key;
    std::string secret;
    std::string session_key;
    std::string user;
};

struct ListenBrainzAccount final {
    std::string server;
    std::string token;
    std::string user;
};

// Only this projection of the account goes back to clients.
struct ListenStatus final {
    std::string user;
    std::string server;
    bool enabled{false};
    std::size_t pending{0};
    std::string message;
    bool library_only{false};
};

struct ListenReply final {
    enum Result { accepted, refused, unavailable, expired, invalid };
    Result result;
    std::string message;
};

// Each service has one sampler per playback, a bounded queue and a worker. Only the
// submission itself runs outside the lock. A reply belongs to the account
// that sent it, even across sign-out and sign-in with identical credentials.
template <class Account> class ListenOutbox final {
  public:
    using Submit = std::function<ListenReply(const Account&, std::span<const HeardListen>, bool)>;
    ListenOutbox(Player& player, Catalogue& catalogue, std::filesystem::path file, Submit submit);
    void add_player(const std::string& id, Player& player, Catalogue& catalogue) {
        const std::lock_guard guard{mutex_};
        samplers_.try_emplace(id, player, catalogue);
    }
    void start();
    void stop() { worker_.stop(); }
    void tick(std::int64_t now_ms, std::int64_t wall_s);

    [[nodiscard]] ListenStatus status() const;
    [[nodiscard]] core::Result<std::uint64_t> account_generation() const;
    [[nodiscard]] core::Result<void> configure(std::optional<Account> account,
                                               std::optional<bool> library_only,
                                               std::optional<std::uint64_t> validated = {});
    [[nodiscard]] core::Result<void> set_library_only(bool on);
    [[nodiscard]] core::Result<std::pair<Account, HeardTrack>>
    feedback(std::optional<std::string> artist, std::optional<std::string> title,
             const std::string& playback);
    [[nodiscard]] std::string api_key() const
        requires std::same_as<Account, LastFmSession>;

  private:
    void load();
    [[nodiscard]] bool save_locked(const std::optional<Account>& account, bool enabled,
                                   bool library_only, bool keep_pending = true) const;
    mutable std::mutex mutex_;
    std::mutex sending_;
    std::filesystem::path file_;
    Submit submit_;
    std::map<std::string, ListenSampler> samplers_;
    std::optional<Account> account_;
    std::deque<HeardListen> pending_;
    std::string message_;
    bool blocked_{false};
    bool enabled_{false};
    bool library_only_{false};
    bool auth_failed_{false};
    bool one_by_one_{false};
    int failures_{0};
    std::int64_t retry_at_ms_{0};
    std::uint64_t generation_{0};
    std::uint64_t last_clear_{0};
    PeriodicWorker worker_;
};

} // namespace trackknife::engine
