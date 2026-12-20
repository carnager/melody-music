// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/listenbrainz.hpp"

#include "scrobbling_http.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <memory>
#include <utility>

namespace trackknife::engine {
namespace {

using protocol::Json;

[[nodiscard]] core::Error listenbrainz_error(std::string message) {
    return core::Error{
        .code = core::ErrorCode::backend, .message = std::move(message), .context = {}};
}

struct Answer final {
    // The HTTP status; 0 when the server could not be reached.
    long status{0};
    Json body;

    [[nodiscard]] bool ok() const { return status >= 200 && status < 300; }
    // What the server said is wrong, or how it failed.
    [[nodiscard]] std::string error() const {
        if (status == 0) {
            return "the server could not be reached";
        }
        if (body.is_object()) {
            if (const auto said = body.find("error"); said != body.end() && said->is_string()) {
                return said->get<std::string>();
            }
        }
        return "the server answered " + std::to_string(status);
    }
};

// One request to the server, authorized with the token. Nothing that
// fails says the token or the URL: neither goes into a message.
[[nodiscard]] Answer request(const std::string& server, const std::string& token,
                             const std::string& path, const Json* body) {
    Answer answer;
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl{curl_easy_init(), curl_easy_cleanup};
    if (!curl) {
        return answer;
    }
    const auto url = server + path;
    const auto authorization = "Authorization: Token " + token;
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers{nullptr,
                                                                        curl_slist_free_all};
    headers.reset(curl_slist_append(headers.release(), authorization.c_str()));
    std::string text;
    if (body != nullptr) {
        headers.reset(curl_slist_append(headers.release(), "Content-Type: application/json"));
        text = body->dump();
        curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS, text.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDSIZE, static_cast<long>(text.size()));
    } else {
        curl_easy_setopt(curl.get(), CURLOPT_HTTPGET, 1L);
    }
    std::string response;
    curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
    curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, "http,https");
    if (scrobbling::perform(curl.get(), url, response) != CURLE_OK) {
        return answer;
    }
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &answer.status);
    answer.body = Json::parse(response, nullptr, false);
    return answer;
}

// The server's root as given, without a trailing slash; nothing when it is
// no http(s) address.
[[nodiscard]] std::optional<std::string> server_root(std::string server) {
    while (!server.empty() && (server.back() == '/' || server.back() == ' ')) {
        server.pop_back();
    }
    while (!server.empty() && server.front() == ' ') {
        server.erase(server.begin());
    }
    const bool web = server.starts_with("https://") || server.starts_with("http://");
    if (!web || server.find_first_of(" \t\r\n?#") != std::string::npos ||
        server.size() <= std::string_view{"https://"}.size()) {
        return std::nullopt;
    }
    return server;
}

[[nodiscard]] Json track_metadata(const HeardTrack& track) {
    Json info{{"media_player", "Melody"}, {"submission_client", "melodyd"}};
    if (track.duration > 0.0) {
        info["duration_ms"] = static_cast<std::int64_t>(track.duration * 1000.0);
    }
    if (!track.recording_mbid.empty()) {
        info["recording_mbid"] = track.recording_mbid;
    }
    if (!track.release_mbid.empty()) {
        info["release_mbid"] = track.release_mbid;
    }
    if (!track.artist_mbids.empty()) {
        info["artist_mbids"] = track.artist_mbids;
    }
    Json metadata{{"artist_name", track.artist},
                  {"track_name", track.title},
                  {"additional_info", std::move(info)}};
    if (!track.album.empty()) {
        metadata["release_name"] = track.album;
    }
    return metadata;
}

ListenReply submit(const ListenBrainzAccount& account, std::span<const HeardListen> batch,
                   bool playing) {
    Json::array_t payload;
    payload.reserve(batch.size());
    for (const auto& listen : batch) {
        Json item = Json::object();
        item["track_metadata"] = track_metadata(listen.track);
        if (!playing) {
            item["listened_at"] = listen.started;
        }
        payload.push_back(std::move(item));
    }
    Json submission = Json::object();
    submission["listen_type"] = playing ? "playing_now" : batch.size() == 1 ? "single" : "import";
    submission["payload"] = std::move(payload);
    const auto answer = request(account.server, account.token, "/1/submit-listens", &submission);
    if (playing) {
        return {};
    }
    if (answer.status == 401) {
        return {ListenReply::expired,
                "The server no longer takes the token; hand the account over again"};
    }
    if (answer.status == 0 || answer.status == 429 || answer.status >= 500) {
        return {ListenReply::unavailable, "ListenBrainz unavailable; listens queued"};
    }
    if (!answer.ok()) {
        return {ListenReply::refused, batch.size() > 1
                                          ? "ListenBrainz refused listens; sending them one by one"
                                          : "Listen refused: " + answer.error()};
    }
    return {ListenReply::accepted, batch.size() == 1
                                       ? "Listen submitted"
                                       : std::to_string(batch.size()) + " listens submitted"};
}
} // namespace

ListenBrainz::ListenBrainz(Player& player, Catalogue& catalogue, std::filesystem::path state_file)
    : outbox_(player, catalogue, std::move(state_file), submit) {}

core::Result<void> ListenBrainz::set_account(std::string server, std::string token,
                                             const std::optional<bool> library_only) {
    const auto root = server_root(std::move(server));
    if (!root) {
        return core::fail(core::ErrorCode::invalid_argument,
                          "a ListenBrainz server is an http(s) "
                          "address, as https://api.listenbrainz.org");
    }
    std::erase_if(token, [](const char c) { return c == ' ' || c == '\n' || c == '\r'; });
    if (token.empty()) {
        return core::fail(core::ErrorCode::invalid_argument,
                          "a ListenBrainz account needs its token");
    }
    const auto generation = outbox_.account_generation();
    if (!generation) {
        return std::unexpected(generation.error());
    }
    // Asked outside the lock: the worker goes on sending meanwhile.
    const auto answer = request(*root, token, "/1/validate-token", nullptr);
    if (!answer.ok()) {
        return std::unexpected(listenbrainz_error("ListenBrainz: " + answer.error()));
    }
    if (!answer.body.is_object() || !answer.body.contains("valid") ||
        answer.body["valid"] != true ||
        (answer.body.contains("user_name") && !answer.body["user_name"].is_string())) {
        return core::fail(core::ErrorCode::unauthorized, "the server did not take this token");
    }
    auto user = answer.body.value("user_name", std::string{});
    return outbox_.configure(
        ListenBrainzAccount{.server = *root, .token = std::move(token), .user = std::move(user)},
        library_only, *generation);
}

core::Result<void> ListenBrainz::love(std::optional<std::string> artist,
                                      std::optional<std::string> title,
                                      std::optional<std::string> recording_mbid, const bool loved) {
    auto target = outbox_.feedback(std::move(artist), std::move(title));
    if (!target) {
        return std::unexpected(std::move(target.error()));
    }
    const auto& [account, track] = *target;
    if (!recording_mbid && !track.recording_mbid.empty()) {
        recording_mbid = track.recording_mbid;
    }
    Json feedback{{"score", loved ? 1 : 0}};
    if (recording_mbid) {
        const auto ids = musicbrainz_ids(*recording_mbid);
        if (ids.size() != 1U) {
            return core::fail(core::ErrorCode::invalid_argument, "not a MusicBrainz recording id");
        }
        feedback["recording_mbid"] = ids.front();
    } else {
        // Not ListenBrainz's own: a server that matches by name takes it.
        feedback["artist_name"] = track.artist;
        feedback["track_name"] = track.title;
    }
    const auto answer =
        request(account.server, account.token, "/1/feedback/recording-feedback", &feedback);
    if (!answer.ok()) {
        return std::unexpected(listenbrainz_error("ListenBrainz: " + answer.error()));
    }
    return {};
}

void register_listenbrainz_methods(protocol::Dispatcher& dispatcher, ListenBrainz& listenbrainz) {
    const auto status_json = [&listenbrainz] {
        const auto status = listenbrainz.status();
        return Json{{"user", status.user.empty() ? Json(nullptr) : Json(status.user)},
                    {"server", status.server.empty() ? Json(nullptr) : Json(status.server)},
                    {"enabled", status.enabled},
                    {"pending", status.pending},
                    {"message", status.message},
                    {"library_only", status.library_only}};
    };
    const auto text = [](const Json& params, const char* key) -> std::optional<std::string> {
        const auto found = params.find(key);
        return found != params.end() && found->is_string() && !found->get<std::string>().empty()
                   ? std::optional{found->get<std::string>()}
                   : std::nullopt;
    };
    // Write-only: the token goes in and never comes back out.
    dispatcher.on("listenbrainz.set_account",
                  [&listenbrainz, status_json](const Json& params) -> core::Result<Json> {
                      auto set = listenbrainz.set_account(
                          params.value("server", std::string{}),
                          params.value("token", std::string{}),
                          params.contains("library_only") && params["library_only"].is_boolean()
                              ? std::optional{params["library_only"].get<bool>()}
                              : std::nullopt);
                      if (!set) {
                          return std::unexpected(std::move(set.error()));
                      }
                      return status_json();
                  });
    dispatcher.on("listenbrainz.clear",
                  [&listenbrainz, status_json](const Json&) -> core::Result<Json> {
                      if (auto cleared = listenbrainz.clear(); !cleared) {
                          return std::unexpected(std::move(cleared.error()));
                      }
                      return status_json();
                  });
    dispatcher.on("listenbrainz.set_options",
                  [&listenbrainz, status_json](const Json& params) -> core::Result<Json> {
                      if (const auto only = params.find("library_only");
                          only != params.end() && only->is_boolean()) {
                          if (auto set = listenbrainz.set_library_only(only->get<bool>()); !set) {
                              return std::unexpected(std::move(set.error()));
                          }
                      }
                      return status_json();
                  });
    dispatcher.on("listenbrainz.status",
                  [status_json](const Json&) -> core::Result<Json> { return status_json(); });
    dispatcher.on("listenbrainz.love",
                  [&listenbrainz, text](const Json& params) -> core::Result<Json> {
                      auto loved = listenbrainz.love(text(params, "artist"), text(params, "title"),
                                                     text(params, "recording_mbid"),
                                                     params.value("loved", true));
                      if (!loved) {
                          return std::unexpected(std::move(loved.error()));
                      }
                      return Json::object();
                  });
}

} // namespace trackknife::engine
