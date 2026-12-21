// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/scrobbling.hpp"
#include "trackknife/engine/catalogue.hpp"

#include "trackknife/core/config_file.hpp"
#include "trackknife/protocol/message.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <curl/curl.h>
#include <fstream>
#include <utility>

namespace trackknife::engine {
namespace {

[[nodiscard]] bool uuid_at(const std::string_view text, const std::size_t at) {
    if (at + 36U > text.size()) {
        return false;
    }
    for (std::size_t index = 0; index < 36U; ++index) {
        const auto c = static_cast<unsigned char>(text[at + index]);
        const bool dash = index == 8U || index == 13U || index == 18U || index == 23U;
        if (dash ? c != '-' : std::isxdigit(c) == 0) {
            return false;
        }
    }
    // Not part of something longer.
    const auto edge = [&text](const std::size_t position) {
        return position >= text.size() ||
               (std::isalnum(static_cast<unsigned char>(text[position])) == 0 &&
                text[position] != '-');
    };
    return (at == 0U || edge(at - 1U)) && edge(at + 36U);
}

// The first value of a field the library indexed, or empty.
[[nodiscard]] std::string first_value(const persistence::TkqRowFacts& facts,
                                      const std::string& field) {
    const auto found = facts.fields.find(field);
    return found == facts.fields.end() || found->second.empty() ? std::string{}
                                                                : found->second.front().first;
}

} // namespace

std::vector<std::string> musicbrainz_ids(const std::string_view value) {
    std::vector<std::string> ids;
    for (std::size_t at = 0; at < value.size();) {
        if (uuid_at(value, at)) {
            std::string id{value.substr(at, 36U)};
            std::ranges::transform(id, id.begin(), [](const unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            if (std::ranges::find(ids, id) == ids.end()) {
                ids.push_back(std::move(id));
            }
            at += 36U;
        } else {
            ++at;
        }
    }
    return ids;
}

ListenSampler::ListenSampler(Player& player, Catalogue& catalogue)
    : player_(&player), catalogue_(&catalogue) {}

void ListenSampler::reset() {
    listen_.reset();
    listen_track_.reset();
    now_playing_.reset();
    started_ = 0;
}

std::optional<HeardTrack> ListenSampler::playing() { return playing_track(player_->state()); }

std::optional<HeardTrack> ListenSampler::playing_track(const Player::State& state) {
    if (state.entry.is_nil()) {
        return std::nullopt;
    }
    if (state.entry == cached_entry_) {
        return cached_track_;
    }
    cached_entry_ = state.entry;
    cached_track_.reset();
    const auto duration =
        state.duration_ms > 0 ? static_cast<double>(state.duration_ms) / 1000.0 : 0.0;
    // The library's tags when the file is in it -- what every client shows --
    // else what the client that queued it said.
    bool in_library = false;
    if (!state.source.raw_path.empty()) {
        auto known = catalogue_->cached_tracks({state.source.raw_path});
        if (known && !known->empty()) {
            in_library = true;
            if (const auto& facts = known->front().facts; !facts.title.empty()) {
                const auto first_id = [&facts](const std::string& field) {
                    auto ids = musicbrainz_ids(first_value(facts, field));
                    return ids.empty() ? std::string{} : std::move(ids.front());
                };
                std::vector<std::string> artists;
                if (const auto found = facts.fields.find("musicbrainzartistid");
                    found != facts.fields.end()) {
                    for (const auto& [value, lowered] : found->second) {
                        for (auto& id : musicbrainz_ids(value)) {
                            if (std::ranges::find(artists, id) == artists.end()) {
                                artists.push_back(std::move(id));
                            }
                        }
                    }
                }
                cached_track_ = HeardTrack{.artist = facts.artist,
                                           .title = facts.title,
                                           .album = facts.album,
                                           .duration = duration,
                                           .in_library = true,
                                           .recording_mbid = first_id("musicbrainztrackid"),
                                           .release_mbid = first_id("musicbrainzalbumid"),
                                           .artist_mbids = std::move(artists)};
                return cached_track_;
            }
        } else if (!known && known.error().code != core::ErrorCode::conflict) {
            // The library could not be asked, which says nothing of whether
            // the file is in it: asked again next time.
            cached_entry_ = {};
        }
    }
    if (const auto entry = player_->entry(state.entry); entry && !entry->title.empty()) {
        HeardTrack queued;
        queued.artist =
            entry->group.artist.empty() ? entry->group.album_artist : entry->group.artist;
        queued.title = entry->title;
        queued.album = entry->group.album;
        queued.duration = duration;
        queued.in_library = in_library;
        cached_track_ = std::move(queued);
    }
    return cached_track_;
}

std::optional<HeardListen> ListenSampler::sample(const std::int64_t now_ms,
                                                 const std::int64_t wall_s,
                                                 const bool library_only) {
    const auto state = player_->state();
    auto track = playing_track(state);
    // A track outside the library, when only the library's count, is
    // nothing playing: no "now playing" and no listen.
    const bool valid = track && !track->artist.empty() && !track->title.empty() &&
                       (!library_only || track->in_library);
    const bool playing = state.status == "playing";
    // Which playback, not which track: the same track played twice is two
    // listens.
    const auto identity = valid ? std::to_string(state.instance) : std::string{};
    const bool eligible =
        listen_.observe(identity, valid ? track->duration : 0.0,
                        static_cast<double>(state.position_ms) / 1000.0, playing, now_ms);
    if (listen_.changed()) {
        now_playing_.reset();
        started_ = 0;
        listen_track_ = valid ? track : std::nullopt;
    }
    if (started_ == 0 && valid && playing) {
        started_ = wall_s;
        now_playing_ = std::move(track);
    }
    if (eligible && listen_track_) {
        return HeardListen{.track = *listen_track_, .started = started_};
    }
    return std::nullopt;
}

std::optional<HeardTrack> ListenSampler::take_now_playing() {
    return std::exchange(now_playing_, std::nullopt);
}

namespace {
using protocol::Json;

template <class Account> constexpr bool lastfm = std::same_as<Account, LastFmSession>;
template <class Account> constexpr auto service = lastfm<Account> ? "Last.fm" : "ListenBrainz";

Json saved_listen(const HeardListen& listen, bool scrobble) {
    const auto& track = listen.track;
    Json item{{scrobble ? "timestamp" : "started", listen.started},
              {"artist", track.artist},
              {"title", track.title},
              {"album", track.album},
              {"duration", track.duration}};
    if (!scrobble) {
        item["recording_mbid"] = track.recording_mbid;
        item["release_mbid"] = track.release_mbid;
        item["artist_mbids"] = track.artist_mbids;
    }
    return item;
}

HeardListen read_listen(const Json& item, bool scrobble) {
    HeardListen listen;
    auto& track = listen.track;
    listen.started = item.value(scrobble ? "timestamp" : "started", std::int64_t{0});
    track.artist = item.value("artist", std::string{});
    track.title = item.value("title", std::string{});
    track.album = item.value("album", std::string{});
    track.duration = item.value("duration", 0.0);
    if (!scrobble) {
        track.recording_mbid = item.value("recording_mbid", std::string{});
        track.release_mbid = item.value("release_mbid", std::string{});
        track.artist_mbids = item.value("artist_mbids", std::vector<std::string>{});
    }
    return listen;
}
} // namespace

template <class Account>
ListenOutbox<Account>::ListenOutbox(Player& player, Catalogue& catalogue,
                                    std::filesystem::path file, Submit submit)
    : file_(std::move(file)), submit_(std::move(submit)) {
    add_player("main", player, catalogue);
    static const auto initialised = curl_global_init(CURL_GLOBAL_DEFAULT);
    static_cast<void>(initialised);
    load();
}

template <class Account> void ListenOutbox<Account>::start() {
    worker_.start(std::chrono::seconds{1}, [this] {
        using namespace std::chrono;
        tick(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count(),
             duration_cast<seconds>(system_clock::now().time_since_epoch()).count());
    });
}

template <class Account> void ListenOutbox<Account>::load() {
    std::error_code error;
    if (!std::filesystem::exists(file_, error) && !error) {
        return;
    }
    // A file we cannot read may hold unsent listens. Never replace it.
    blocked_ = true;
    message_ = std::string{"Unreadable "} + service<Account> + " state file";
    std::ifstream input{file_};
    try {
        const auto document = Json::parse(input, nullptr, false);
        if (!document.is_object() || document.value("version", 0) != 1) {
            return;
        }
        const auto text = [&](const char* key) { return document.value(key, std::string{}); };
        std::optional<Account> account;
        if constexpr (lastfm<Account>) {
            if (auto key = text("session"); !key.empty()) {
                account = Account{text("key"), text("secret"), std::move(key), text("user")};
            }
        } else if (auto token = text("token"); !token.empty()) {
            account = Account{text("server"), std::move(token), text("user")};
        }
        std::deque<HeardListen> pending;
        if (const auto items = document.find("pending"); items != document.end()) {
            if (!items->is_array()) {
                return;
            }
            for (const auto& item : *items) {
                pending.push_back(read_listen(item, lastfm<Account>));
            }
        }
        const bool only = document.value("library_only", false);
        enabled_ = account && (!lastfm<Account> || document.value("enabled", false));
        library_only_ = only;
        account_ = std::move(account);
        pending_ = std::move(pending);
        blocked_ = false;
        message_.clear();
    } catch (const Json::exception&) {
        // A wrong field type is just as unreadable as broken JSON.
        return;
    }
}

template <class Account>
bool ListenOutbox<Account>::save_locked(const std::optional<Account>& account, bool enabled,
                                        bool library_only, bool keep_pending) const {
    Json document{{"version", 1}, {"library_only", library_only}};
    if constexpr (lastfm<Account>) {
        document["enabled"] = enabled;
        if (account) {
            document["key"] = account->api_key;
            document["secret"] = account->secret;
            document["session"] = account->session_key;
        }
    } else if (account) {
        document["server"] = account->server;
        document["token"] = account->token;
    }
    if (account) {
        document["user"] = account->user;
    }
    Json::array_t pending;
    if (keep_pending) {
        pending.reserve(pending_.size());
        for (const auto& listen : pending_) {
            pending.push_back(saved_listen(listen, lastfm<Account>));
        }
    }
    document["pending"] = std::move(pending);
    return core::write_private_state(file_, document.dump()).has_value();
}

template <class Account>
core::Result<std::uint64_t> ListenOutbox<Account>::account_generation() const {
    const std::lock_guard guard{mutex_};
    if (blocked_) {
        return core::fail(core::ErrorCode::backend, message_);
    }
    return generation_;
}

template <class Account>
core::Result<void> ListenOutbox<Account>::configure(std::optional<Account> account,
                                                    std::optional<bool> library_only,
                                                    std::optional<std::uint64_t> validated) {
    const std::lock_guard guard{mutex_};
    if (blocked_) {
        return core::fail(core::ErrorCode::backend, message_);
    }
    if (validated && *validated != generation_) {
        return core::fail(core::ErrorCode::conflict, "Account changed during token validation");
    }
    bool keep = account && account_ && account->user == account_->user;
    if constexpr (!lastfm<Account>) {
        keep = keep && account->server == account_->server;
    }
    const bool only = library_only.value_or(library_only_);
    if (!save_locked(account, account.has_value(), only, keep)) {
        const auto what = account ? (lastfm<Account> ? " session" : " account") : " state";
        return core::fail(core::ErrorCode::backend,
                          std::string{"could not save the "} + service<Account> + what);
    }
    ++generation_;
    if (!keep) {
        last_clear_ = generation_;
        pending_.clear();
    }
    account_ = std::move(account);
    enabled_ = account_.has_value();
    library_only_ = only;
    auth_failed_ = one_by_one_ = false;
    failures_ = 0;
    retry_at_ms_ = 0;
    for (auto& [id, sampler] : samplers_)
        sampler.reset();
    message_ = enabled_          ? "Connected"
               : lastfm<Account> ? "Signed out; unsent scrobbles dropped"
                                 : "Signed out; unsent listens dropped";
    return {};
}

template <class Account> core::Result<void> ListenOutbox<Account>::set_library_only(bool on) {
    const std::lock_guard guard{mutex_};
    if (blocked_) {
        return core::fail(core::ErrorCode::backend, message_);
    }
    if (!save_locked(account_, enabled_, on)) {
        return core::fail(core::ErrorCode::backend,
                          std::string{"could not save the "} + service<Account> + " state");
    }
    library_only_ = on;
    return {};
}

template <class Account> ListenStatus ListenOutbox<Account>::status() const {
    const std::lock_guard guard{mutex_};
    ListenStatus status{.user = account_ ? account_->user : std::string{},
                        .server = {},
                        .enabled = enabled_ && (lastfm<Account> || !auth_failed_),
                        .pending = pending_.size(),
                        .message = message_,
                        .library_only = library_only_};
    if constexpr (!lastfm<Account>) {
        if (account_) {
            status.server = account_->server;
        }
    }
    return status;
}

template <class Account>
std::string ListenOutbox<Account>::api_key() const
    requires std::same_as<Account, LastFmSession>
{
    const std::lock_guard guard{mutex_};
    return account_ ? account_->api_key : std::string{};
}

template <class Account>
core::Result<std::pair<Account, HeardTrack>>
ListenOutbox<Account>::feedback(std::optional<std::string> artist, std::optional<std::string> title,
                                const std::string& playback) {
    const std::lock_guard guard{mutex_};
    if (!account_) {
        return core::fail(core::ErrorCode::unsupported,
                          std::string{"no "} + service<Account> + " account on this engine");
    }
    HeardTrack track;
    if (artist && title) {
        track.artist = std::move(*artist);
        track.title = std::move(*title);
    } else {
        const auto sampler = samplers_.find(playback);
        if (sampler == samplers_.end())
            return core::fail(core::ErrorCode::not_found, "no such playback");
        auto playing = sampler->second.playing();
        if (!playing || playing->artist.empty() || playing->title.empty()) {
            return core::fail(core::ErrorCode::not_found, "nothing is playing to love");
        }
        track = std::move(*playing);
    }
    return std::pair{*account_, std::move(track)};
}

template <class Account>
void ListenOutbox<Account>::tick(std::int64_t now_ms, std::int64_t wall_s) {
    const std::unique_lock sending{sending_, std::try_to_lock};
    if (!sending) {
        return;
    }
    constexpr std::size_t capacity = lastfm<Account> ? 1'000U : 10'000U;
    // ListenBrainz accepts larger imports. Keep each request short.
    constexpr std::size_t batch_limit = lastfm<Account> ? 1U : 50U;
    std::unique_lock lock{mutex_};
    if (!enabled_) {
        return;
    }
    for (auto& [id, sampler] : samplers_) {
        auto listen = sampler.sample(now_ms, wall_s, library_only_);
        if (!listen)
            continue;
        if (pending_.size() >= capacity) {
            message_ = lastfm<Account> ? "Scrobble outbox is full" : "Listen outbox is full";
        } else {
            pending_.push_back(std::move(*listen));
            if (!save_locked(account_, enabled_, library_only_)) {
                message_ = lastfm<Account> ? "Could not save a pending scrobble"
                                           : "Could not save a listen";
            }
        }
    }
    if (auth_failed_ || now_ms < retry_at_ms_) {
        return;
    }
    std::vector<HeardListen> batch;
    // One account has one now-playing field. Submit every eligible
    // listen, but only the latest start in this round for that field.
    std::optional<HeardTrack> playing;
    for (auto& [id, sampler] : samplers_) {
        if (auto started = sampler.take_now_playing())
            playing = std::move(started);
    }
    if (playing) {
        batch.push_back({.track = std::move(*playing), .started = 0});
    } else if (!pending_.empty()) {
        const auto count = one_by_one_ ? 1U : std::min(pending_.size(), batch_limit);
        batch.assign(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(count));
    } else {
        return;
    }
    const auto account = *account_;
    const auto generation = generation_;
    lock.unlock();
    auto reply = submit_(account, batch, playing.has_value());
    if (playing) {
        return; // A missed now-playing announcement is never retried.
    }
    lock.lock();
    // A credential refresh for the same account keeps its queue. Honour
    // an acceptance for that queue, never a failure for the old credentials.
    if (generation < last_clear_ ||
        (generation != generation_ && reply.result != ListenReply::accepted)) {
        return;
    }
    message_ = std::move(reply.message);
    switch (reply.result) {
    case ListenReply::expired:
        auth_failed_ = true;
        return;
    case ListenReply::unavailable:
        failures_ = std::min(failures_ + 1, 8);
        retry_at_ms_ = now_ms + (std::int64_t{1} << failures_) * 1'000;
        return;
    case ListenReply::invalid:
        retry_at_ms_ = now_ms + 60'000;
        return;
    case ListenReply::refused:
        if (batch.size() > 1) {
            one_by_one_ = true;
            return;
        }
        break;
    case ListenReply::accepted:
        failures_ = 0;
        break;
    }
    pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(batch.size()));
    if (pending_.empty()) {
        one_by_one_ = false;
    }
    if (!save_locked(account_, enabled_, library_only_) && reply.result == ListenReply::accepted) {
        message_ = lastfm<Account> ? "Could not save a scrobble acknowledgement"
                                   : "Could not save a listen's acknowledgement";
    }
}

template class ListenOutbox<LastFmSession>;
template class ListenOutbox<ListenBrainzAccount>;

} // namespace trackknife::engine
