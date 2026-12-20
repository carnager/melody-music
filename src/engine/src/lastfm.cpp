// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/lastfm.hpp"

#include "scrobbling_http.hpp"

#include <curl/curl.h>
#include <openssl/evp.h>

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <utility>

namespace trackknife::engine {
namespace {

using protocol::Json;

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
    : endpoint_(std::move(endpoint)),
      outbox_(player, catalogue, std::move(state_file),
              [this](const Session& session, std::span<const HeardListen> batch, bool playing) {
                  return submit(session, batch, playing);
              }) {}

core::Result<void> LastFm::set_session(Session session, const std::optional<bool> library_only) {
    if (session.api_key.size() != 32U || session.secret.size() != 32U ||
        session.session_key.empty() || session.user.empty()) {
        return core::fail(core::ErrorCode::invalid_argument,
                          "a Last.fm session needs the 32-character "
                          "API key and secret, the session key and "
                          "the user");
    }
    return outbox_.configure(std::move(session), library_only);
}

ListenReply LastFm::submit(const Session& session, std::span<const HeardListen> batch,
                           bool now_playing) {
    const auto& track = batch.front().track;
    std::vector<std::pair<std::string, std::string>> params{
        {"artist", track.artist},
        {"track", track.title},
        {"album", track.album},
        {"duration", std::to_string(static_cast<int>(track.duration))}};
    if (!now_playing) {
        params.emplace_back("timestamp", std::to_string(batch.front().started));
    }
    auto answer =
        call(now_playing ? "track.updateNowPlaying" : "track.scrobble", std::move(params), session);
    if (now_playing) {
        return {};
    }
    if (!answer) {
        long reported = -1;
        for (const auto& [key, value] : answer.error().context) {
            if (key == "code") {
                reported = std::stol(value);
            }
        }
        if (reported == 9) {
            return {ListenReply::expired, "Last.fm session expired; sign in again"};
        }
        if (retryable(reported)) {
            return {ListenReply::unavailable, "Last.fm unavailable; scrobble queued"};
        }
        return {ListenReply::refused, "Scrobble rejected (code " + std::to_string(reported) + ")"};
    }
    // A single scrobble can only be accepted once or ignored once. Last.fm
    // returns both JSON numbers and strings. Anything else stays queued.
    const auto counts = answer->find("scrobbles");
    if (counts != answer->end() && counts->is_object()) {
        const auto attr = counts->find("@attr");
        if (attr != counts->end() && attr->is_object()) {
            const auto count = [&](const char* key) {
                const auto n = attr->find(key);
                if (n == attr->end() || *n == "0" || *n == 0) {
                    return 0;
                }
                return *n == "1" || *n == 1 ? 1 : -1;
            };
            const auto accepted = count("accepted");
            const auto ignored = count("ignored");
            if (accepted + ignored == 1) {
                return {ListenReply::accepted,
                        ignored ? "Last.fm ignored the scrobble (metadata or timestamp)"
                                : "Scrobble submitted"};
            }
        }
    }
    return {ListenReply::invalid, "Invalid scrobble acknowledgement"};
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
        code = parsed["error"].is_number_integer() ? parsed["error"].get<long>() : -1;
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
    auto target = outbox_.feedback(std::move(artist), std::move(title));
    if (!target) {
        return std::unexpected(std::move(target.error()));
    }
    const auto& [session, track] = *target;
    auto answer = call(loved ? "track.love" : "track.unlove",
                       {{"artist", track.artist}, {"track", track.title}}, session);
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
    const auto api_key = outbox_.api_key();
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
