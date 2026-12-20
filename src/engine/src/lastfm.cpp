// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/lastfm.hpp"
#include "trackknife/core/config_file.hpp"

#include "scrobbling_http.hpp"

#include <curl/curl.h>
#include <openssl/evp.h>

#include <array>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <utility>

namespace trackknife::engine {
namespace {

using protocol::Json;

constexpr std::size_t pending_limit = 1'000U;

[[nodiscard]] core::Error lastfm_error(std::string message) {
    return core::Error{
        .code = core::ErrorCode::backend, .message = std::move(message), .context = {}};
}

// Last.fm's request signature: every parameter but the format, sorted by
// name, name and value run together, the shared secret after, as MD5 hex.
[[nodiscard]] std::string signature(const std::map<std::string, std::string>& params,
                                    const std::string& secret) {
    std::string text;
    for (const auto& [name, value] : params) {
        if (name == "format" || name == "callback") {
            continue;
        }
        text += name;
        text += value;
    }
    text += secret;
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int length = 0;
    EVP_Digest(text.data(), text.size(), digest.data(), &length, EVP_md5(), nullptr);
    static constexpr char digits[] = "0123456789abcdef";
    std::string hex;
    for (unsigned int index = 0; index < length; ++index) {
        hex.push_back(digits[digest[index] >> 4U]);
        hex.push_back(digits[digest[index] & 0x0FU]);
    }
    return hex;
}

// Whether a failure is worth retrying later: the network, or Last.fm busy
// or down -- as opposed to a request it will never accept.
[[nodiscard]] bool retryable(const long code) {
    return code == -1 || code == 11 || code == 16 || code == 29 || code == 429 || code >= 500;
}

// Signed submissions and unsigned lookups use the same form encoding.
// Preserve the caller's order, including repeated parameters in a lookup.
[[nodiscard]] core::Result<std::string> form_data(CURL* curl, const auto& params) {
    std::string text;
    for (const auto& [name, value] : params) {
        if (!text.empty()) {
            text += '&';
        }
        using Escaped = std::unique_ptr<char, decltype(&curl_free)>;
        Escaped key{curl_easy_escape(curl, name.c_str(), static_cast<int>(name.size())), curl_free};
        Escaped encoded{curl_easy_escape(curl, value.c_str(), static_cast<int>(value.size())),
                        curl_free};
        if (!key || !encoded) {
            return std::unexpected(lastfm_error("could not encode an HTTP request"));
        }
        text += key.get();
        text += '=';
        text += encoded.get();
    }
    return text;
}

} // namespace

LastFm::LastFm(Player& player, Catalogue& catalogue, std::filesystem::path state_file,
               std::string endpoint)
    : state_file_(std::move(state_file)), endpoint_(std::move(endpoint)),
      sampler_(player, catalogue) {
    static const auto initialised = curl_global_init(CURL_GLOBAL_DEFAULT);
    static_cast<void>(initialised);
    load();
}

void LastFm::start() {
    worker_.start(std::chrono::seconds{1}, [this] {
        const auto [now_ms, wall_s] = listen_time();
        tick(now_ms, wall_s);
    });
}

void LastFm::load() {
    std::error_code missing;
    if (!std::filesystem::exists(state_file_, missing)) {
        return;
    }
    std::ifstream input{state_file_};
    const auto document = Json::parse(input, nullptr, false);
    if (document.is_discarded() || !document.is_object() || document.value("version", 0) != 1) {
        // Kept as it is rather than overwritten: it may hold scrobbles.
        blocked_ = true;
        message_ = "Unreadable Last.fm state file";
        return;
    }
    if (!document.value("session", std::string{}).empty()) {
        session_ = Session{.api_key = document.value("key", std::string{}),
                           .secret = document.value("secret", std::string{}),
                           .session_key = document.value("session", std::string{}),
                           .user = document.value("user", std::string{})};
    }
    enabled_ = document.value("enabled", false);
    library_only_ = document.value("library_only", false);
    if (const auto pending = document.find("pending");
        pending != document.end() && pending->is_array()) {
        for (const auto& item : *pending) {
            HeardTrack track;
            track.artist = item.value("artist", std::string{});
            track.title = item.value("title", std::string{});
            track.album = item.value("album", std::string{});
            track.duration = item.value("duration", 0.0);
            pending_.push_back(HeardListen{.track = std::move(track),
                                           .started = item.value("timestamp", std::int64_t{0})});
        }
    }
}

bool LastFm::save_locked() {
    if (blocked_) {
        return false;
    }
    Json document = Json::object();
    document["version"] = 1;
    document["enabled"] = enabled_;
    document["library_only"] = library_only_;
    if (session_) {
        document["key"] = session_->api_key;
        document["secret"] = session_->secret;
        document["session"] = session_->session_key;
        document["user"] = session_->user;
    }
    auto pending = Json::array();
    for (const auto& item : pending_) {
        pending.push_back({{"artist", item.track.artist},
                           {"title", item.track.title},
                           {"album", item.track.album},
                           {"duration", item.track.duration},
                           {"timestamp", item.started}});
    }
    document["pending"] = std::move(pending);
    return core::write_private_state(state_file_, document.dump()).has_value();
}

core::Result<void> LastFm::set_session(Session session, const std::optional<bool> library_only) {
    if (session.api_key.size() != 32U || session.secret.size() != 32U ||
        session.session_key.empty() || session.user.empty()) {
        return core::fail(core::ErrorCode::invalid_argument,
                          "a Last.fm session needs the 32-character "
                          "API key and secret, the session key and "
                          "the user");
    }
    const std::lock_guard guard{mutex_};
    if (blocked_) {
        return std::unexpected(lastfm_error(message_));
    }
    // Another account's unsent scrobbles are not this one's to send.
    if (!session_ || session_->user != session.user) {
        pending_.clear();
    }
    session_ = std::move(session);
    enabled_ = true;
    if (library_only) {
        library_only_ = *library_only;
    }
    auth_failed_ = false;
    failures_ = 0;
    retry_at_ms_ = 0;
    sampler_.reset();
    message_ = "Connected";
    if (!save_locked()) {
        return std::unexpected(lastfm_error("could not save the Last.fm session"));
    }
    return {};
}

core::Result<void> LastFm::set_library_only(const bool on) {
    const std::lock_guard guard{mutex_};
    if (blocked_) {
        return std::unexpected(lastfm_error(message_));
    }
    library_only_ = on;
    if (!save_locked()) {
        return std::unexpected(lastfm_error("could not save the Last.fm state"));
    }
    return {};
}

core::Result<void> LastFm::clear() {
    const std::lock_guard guard{mutex_};
    if (blocked_) {
        return std::unexpected(lastfm_error(message_));
    }
    session_.reset();
    enabled_ = false;
    pending_.clear();
    sampler_.reset();
    message_ = "Signed out; unsent scrobbles dropped";
    if (!save_locked()) {
        return std::unexpected(lastfm_error("could not save the Last.fm state"));
    }
    return {};
}

LastFm::Status LastFm::status() const {
    const std::lock_guard guard{mutex_};
    return Status{.user = session_ ? session_->user : std::string{},
                  .enabled = enabled_ && session_.has_value(),
                  .pending = pending_.size(),
                  .message = message_,
                  .library_only = library_only_};
}

void LastFm::tick(const std::int64_t now_ms, const std::int64_t wall_s) {
    {
        const std::lock_guard guard{mutex_};
        if (blocked_ || !session_ || !enabled_) {
            sampler_.reset();
            return;
        }
        if (auto listen = sampler_.sample(now_ms, wall_s, library_only_)) {
            if (pending_.size() >= pending_limit) {
                message_ = "Scrobble outbox is full";
            } else {
                pending_.push_back(std::move(*listen));
                if (!save_locked()) {
                    message_ = "Could not save a pending scrobble";
                }
            }
        }
    }
    flush(now_ms);
}

void LastFm::flush(const std::int64_t now_ms) {
    Session session;
    HeardTrack track;
    std::int64_t timestamp = 0;
    bool now_playing = false;
    {
        const std::lock_guard guard{mutex_};
        if (blocked_ || auth_failed_ || !session_ || !enabled_ || now_ms < retry_at_ms_) {
            return;
        }
        if (auto playing = sampler_.take_now_playing()) {
            track = std::move(*playing);
            now_playing = true;
        } else if (!pending_.empty()) {
            track = pending_.front().track;
            timestamp = pending_.front().started;
        } else {
            return;
        }
        session = *session_;
    }
    std::vector<std::pair<std::string, std::string>> params{
        {"artist", track.artist},
        {"track", track.title},
        {"album", track.album},
        {"duration", std::to_string(static_cast<int>(track.duration))}};
    if (!now_playing) {
        params.emplace_back("timestamp", std::to_string(timestamp));
    }
    auto answer =
        call(now_playing ? "track.updateNowPlaying" : "track.scrobble", std::move(params), session);
    if (now_playing) {
        return; // Best effort: a missed "now playing" is not worth a retry.
    }
    const std::lock_guard guard{mutex_};
    if (!answer) {
        const auto& context = answer.error().context;
        long reported = -1;
        for (const auto& [key, value] : context) {
            if (key == "code") {
                reported = std::stol(value);
            }
        }
        if (reported == 9) {
            auth_failed_ = true;
            message_ = "Last.fm session expired; sign in again";
            return;
        }
        if (retryable(reported)) {
            failures_ = std::min(failures_ + 1, 8);
            retry_at_ms_ = now_ms + (std::int64_t{1} << failures_) * 1'000;
            message_ = "Last.fm unavailable; scrobble queued";
            return;
        }
        // Refused for good: dropped, so it does not hold up the rest.
        if (!pending_.empty()) {
            pending_.pop_front();
        }
        message_ = "Scrobble rejected (code " + std::to_string(reported) + ")";
        static_cast<void>(save_locked());
        return;
    }
    const auto attributes =
        answer->value("scrobbles", Json::object()).value("@attr", Json::object());
    const auto count = [&attributes](const char* key) {
        const auto value = attributes.find(key);
        if (value == attributes.end()) {
            return 0;
        }
        return value->is_string() ? std::stoi(value->get<std::string>()) : value->get<int>();
    };
    if (count("accepted") + count("ignored") != 1) {
        retry_at_ms_ = now_ms + 60'000;
        message_ = "Invalid scrobble acknowledgement";
        return;
    }
    if (!pending_.empty()) {
        pending_.pop_front();
    }
    failures_ = 0;
    message_ = count("ignored") > 0 ? "Last.fm ignored the scrobble (metadata or timestamp)"
                                    : "Scrobble submitted";
    if (!save_locked()) {
        message_ = "Could not save a scrobble acknowledgement";
    }
}

core::Result<Json> LastFm::call(const std::string& method,
                                std::vector<std::pair<std::string, std::string>> params,
                                const Session& session) {
    std::map<std::string, std::string> signed_params{params.begin(), params.end()};
    signed_params["method"] = method;
    signed_params["api_key"] = session.api_key;
    signed_params["sk"] = session.session_key;
    signed_params["api_sig"] = signature(signed_params, session.secret);
    signed_params["format"] = "json";

    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl{curl_easy_init(), curl_easy_cleanup};
    if (!curl) {
        return std::unexpected(lastfm_error("could not start an HTTP request"));
    }
    auto body = form_data(curl.get(), signed_params);
    if (!body) {
        return std::unexpected(std::move(body.error()));
    }
    std::string response;
    curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS, body->c_str());
    curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDSIZE, static_cast<long>(body->size()));
    const auto performed = scrobbling::perform(curl.get(), endpoint_, response);
    long http_status = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &http_status);
    const auto parsed = Json::parse(response, nullptr, false);
    long code = 0;
    if (performed != CURLE_OK) {
        code = -1;
    } else if (!parsed.is_discarded() && parsed.is_object() && parsed.contains("error")) {
        code = parsed.value("error", 0L);
    } else if (http_status >= 400) {
        code = http_status;
    } else if (parsed.is_discarded() || !parsed.is_object()) {
        code = -1;
    }
    if (code != 0) {
        return std::unexpected(
            core::Error{.code = code == -1 ? core::ErrorCode::io : core::ErrorCode::backend,
                        .message = "Last.fm request failed (code " + std::to_string(code) + ")",
                        .context = {{.key = "code", .value = std::to_string(code)}}});
    }
    return parsed;
}

core::Result<void> LastFm::love(std::optional<std::string> artist, std::optional<std::string> title,
                                const bool loved) {
    Session session;
    {
        const std::lock_guard guard{mutex_};
        if (!session_) {
            return core::fail(core::ErrorCode::unsupported, "no Last.fm account on this engine");
        }
        session = *session_;
        if (!artist || !title) {
            // The one playing.
            const auto track = sampler_.playing();
            if (!track || track->artist.empty() || track->title.empty()) {
                return core::fail(core::ErrorCode::not_found, "nothing is playing to love");
            }
            artist = track->artist;
            title = track->title;
        }
    }
    auto answer = call(loved ? "track.love" : "track.unlove",
                       {{"artist", *artist}, {"track", *title}}, session);
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    return {};
}

core::Result<std::vector<LastFmSuggestion>> parse_lastfm_suggestions(const Json& answer,
                                                                     const std::size_t limit) {
    if (!answer.is_object()) {
        return std::unexpected(lastfm_error("Last.fm answered with something else than JSON"));
    }
    if (answer.contains("error")) {
        const auto message = answer.find("message");
        return std::unexpected(lastfm_error(message != answer.end() && message->is_string()
                                                ? "Last.fm: " + message->get<std::string>()
                                                : std::string{"Last.fm refused the request"}));
    }
    const Json* tracks = nullptr;
    for (const auto* field : {"similartracks", "lovedtracks", "toptracks", "tracks"}) {
        if (const auto found = answer.find(field); found != answer.end() && found->is_object()) {
            if (const auto listed = found->find("track"); listed != found->end()) {
                tracks = &*listed;
            }
        }
    }
    if (tracks == nullptr || !(tracks->is_array() || tracks->is_object())) {
        return std::unexpected(lastfm_error("Last.fm's answer has no tracks"));
    }
    const auto one = [](const Json& track) -> std::optional<LastFmSuggestion> {
        if (!track.is_object()) {
            return std::nullopt;
        }
        const auto text = [](const Json& value) {
            return value.is_string() ? value.get<std::string>() : std::string{};
        };
        const auto artist = track.find("artist");
        const auto name = track.find("name");
        LastFmSuggestion suggestion;
        if (artist != track.end()) {
            suggestion.artist =
                artist->is_object() ? text(artist->value("name", Json{})) : text(*artist);
        }
        if (name != track.end()) {
            suggestion.title = text(*name);
        }
        if (suggestion.artist.empty() || suggestion.title.empty()) {
            return std::nullopt;
        }
        return suggestion;
    };
    std::vector<LastFmSuggestion> suggestions;
    const auto add = [&](const Json& track) {
        if (suggestions.size() < limit) {
            if (auto suggestion = one(track)) {
                suggestions.push_back(std::move(*suggestion));
            }
        }
    };
    if (tracks->is_array()) {
        for (const auto& track : *tracks) {
            add(track);
        }
    } else {
        add(*tracks);
    }
    return suggestions;
}

core::Result<std::vector<LastFmSuggestion>>
LastFm::suggestions(const std::string& method,
                    const std::vector<std::pair<std::string, std::string>>& params,
                    const std::size_t limit) const {
    std::string api_key;
    {
        const std::lock_guard guard{mutex_};
        if (session_) {
            api_key = session_->api_key;
        }
    }
    if (api_key.empty()) {
        return core::fail(core::ErrorCode::unsupported,
                          "Sign in to Last.fm in Melody (Last.fm settings) to use "
                          "Last.fm dynamic playlists on this engine");
    }
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl{curl_easy_init(), curl_easy_cleanup};
    if (!curl) {
        return std::unexpected(lastfm_error("could not start an HTTP request"));
    }
    std::vector<std::pair<std::string, std::string>> query{params};
    query.emplace_back("method", method);
    query.emplace_back("api_key", api_key);
    query.emplace_back("limit", std::to_string(limit));
    query.emplace_back("format", "json");
    auto encoded = form_data(curl.get(), query);
    if (!encoded) {
        return std::unexpected(std::move(encoded.error()));
    }
    const auto url = endpoint_ + '?' + *encoded;
    std::string response;
    curl_easy_setopt(curl.get(), CURLOPT_HTTPGET, 1L);
    if (scrobbling::perform(curl.get(), url, response) != CURLE_OK) {
        // Not curl's own text: it can carry the URL, and with it the key.
        return core::fail(core::ErrorCode::io, "Last.fm could not be reached");
    }
    return parse_lastfm_suggestions(Json::parse(response, nullptr, false), limit);
}

void register_lastfm_methods(protocol::Dispatcher& dispatcher, LastFm& lastfm) {
    const auto status_json = [&lastfm] {
        const auto status = lastfm.status();
        return Json{{"user", status.user.empty() ? Json(nullptr) : Json(status.user)},
                    {"enabled", status.enabled},
                    {"pending", status.pending},
                    {"message", status.message},
                    {"library_only", status.library_only}};
    };
    // Write-only: the session goes in and never comes back out.
    dispatcher.on("lastfm.set_session",
                  [&lastfm, status_json](const Json& params) -> core::Result<Json> {
                      auto set = lastfm.set_session(
                          LastFm::Session{.api_key = params.value("api_key", std::string{}),
                                          .secret = params.value("secret", std::string{}),
                                          .session_key = params.value("session_key", std::string{}),
                                          .user = params.value("user", std::string{})},
                          params.contains("library_only") && params["library_only"].is_boolean()
                              ? std::optional{params["library_only"].get<bool>()}
                              : std::nullopt);
                      if (!set) {
                          return std::unexpected(std::move(set.error()));
                      }
                      return status_json();
                  });
    dispatcher.on("lastfm.clear", [&lastfm, status_json](const Json&) -> core::Result<Json> {
        if (auto cleared = lastfm.clear(); !cleared) {
            return std::unexpected(std::move(cleared.error()));
        }
        return status_json();
    });
    dispatcher.on("lastfm.set_options",
                  [&lastfm, status_json](const Json& params) -> core::Result<Json> {
                      if (const auto only = params.find("library_only");
                          only != params.end() && only->is_boolean()) {
                          if (auto set = lastfm.set_library_only(only->get<bool>()); !set) {
                              return std::unexpected(std::move(set.error()));
                          }
                      }
                      return status_json();
                  });
    dispatcher.on("lastfm.status",
                  [status_json](const Json&) -> core::Result<Json> { return status_json(); });
    dispatcher.on("lastfm.love", [&lastfm](const Json& params) -> core::Result<Json> {
        const auto text = [&params](const char* key) -> std::optional<std::string> {
            const auto found = params.find(key);
            return found != params.end() && found->is_string() && !found->get<std::string>().empty()
                       ? std::optional{found->get<std::string>()}
                       : std::nullopt;
        };
        auto loved = lastfm.love(text("artist"), text("title"), params.value("loved", true));
        if (!loved) {
            return std::unexpected(std::move(loved.error()));
        }
        return Json::object();
    });
}

} // namespace trackknife::engine
