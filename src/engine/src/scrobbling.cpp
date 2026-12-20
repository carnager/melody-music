// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/scrobbling.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <system_error>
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

ListenTime listen_time() {
    using namespace std::chrono;
    return {duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count(),
            duration_cast<seconds>(system_clock::now().time_since_epoch()).count()};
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

bool write_private_state(const std::filesystem::path& file, const std::string& text) {
    std::error_code ignored;
    std::filesystem::create_directories(file.parent_path(), ignored);
    const auto temporary = file.string() + ".new";
    const auto descriptor =
        ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (descriptor < 0) {
        return false;
    }
    const bool written =
        ::write(descriptor, text.data(), text.size()) == static_cast<ssize_t>(text.size()) &&
        ::fsync(descriptor) == 0;
    ::close(descriptor);
    return written && ::rename(temporary.c_str(), file.c_str()) == 0;
}

} // namespace trackknife::engine
