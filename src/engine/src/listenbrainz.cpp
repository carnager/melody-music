// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/listenbrainz.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <memory>
#include <utility>

namespace trackknife::engine {
namespace {

using protocol::Json;

constexpr std::size_t pending_limit = 10'000U;
// Listens sent in one request when many wait: ListenBrainz takes up to a
// thousand at once, but a smaller batch keeps a request quick.
constexpr std::size_t batch_limit = 50U;
constexpr std::size_t response_limit = 1024U * 1024U;
constexpr long request_timeout_ms = 8'000;

[[nodiscard]] core::Error listenbrainz_error(std::string message) {
    return core::Error{
        .code = core::ErrorCode::backend, .message = std::move(message), .context = {}};
}

std::size_t collect(char* data, const std::size_t size, const std::size_t count, void* target) {
    auto& body = *static_cast<std::string*>(target);
    const auto bytes = size * count;
    if (body.size() + bytes > response_limit) {
        return 0; // aborts the transfer
    }
    body.append(data, bytes);
    return bytes;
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
    curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, request_timeout_ms);
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, "melodyd");
    if (curl_easy_perform(curl.get()) != CURLE_OK) {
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

[[nodiscard]] Json listen_json(const HeardListen& listen) {
    const auto& track = listen.track;
    return Json{{"started", listen.started},
                {"artist", track.artist},
                {"title", track.title},
                {"album", track.album},
                {"duration", track.duration},
                {"recording_mbid", track.recording_mbid},
                {"release_mbid", track.release_mbid},
                {"artist_mbids", track.artist_mbids}};
}

[[nodiscard]] HeardListen listen_from(const Json& item) {
    HeardListen listen{.track =
                           HeardTrack{.artist = item.value("artist", std::string{}),
                                      .title = item.value("title", std::string{}),
                                      .album = item.value("album", std::string{}),
                                      .duration = item.value("duration", 0.0),
                                      .in_library = false,
                                      .recording_mbid = item.value("recording_mbid", std::string{}),
                                      .release_mbid = item.value("release_mbid", std::string{}),
                                      .artist_mbids = {}},
                       .started = item.value("started", std::int64_t{0})};
    if (const auto artists = item.find("artist_mbids");
        artists != item.end() && artists->is_array()) {
        for (const auto& id : *artists) {
            if (id.is_string()) {
                listen.track.artist_mbids.push_back(id.get<std::string>());
            }
        }
    }
    return listen;
}

} // namespace

ListenBrainz::ListenBrainz(Player& player, Catalogue& catalogue, std::filesystem::path state_file)
    : state_file_(std::move(state_file)), sampler_(player, catalogue) {
    static const auto initialised = curl_global_init(CURL_GLOBAL_DEFAULT);
    static_cast<void>(initialised);
    load();
}

ListenBrainz::~ListenBrainz() { stop(); }

void ListenBrainz::start() {
    if (running_.exchange(true)) {
        return;
    }
    pause_.reset();
    worker_ = std::thread{[this] {
        while (running_.load()) {
            const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now().time_since_epoch())
                                 .count();
            const auto wall = std::chrono::duration_cast<std::chrono::seconds>(
                                  std::chrono::system_clock::now().time_since_epoch())
                                  .count();
            tick(now, wall);
            static_cast<void>(pause_.wait(std::chrono::milliseconds{1'000}));
        }
    }};
}

void ListenBrainz::stop() {
    if (!running_.exchange(false)) {
        return;
    }
    pause_.interrupt();
    if (worker_.joinable()) {
        worker_.join();
    }
}

void ListenBrainz::load() {
    std::error_code missing;
    if (!std::filesystem::exists(state_file_, missing)) {
        return;
    }
    std::ifstream input{state_file_};
    const auto document = Json::parse(input, nullptr, false);
    if (document.is_discarded() || !document.is_object() || document.value("version", 0) != 1) {
        // Kept as it is rather than overwritten: it may hold listens.
        blocked_ = true;
        message_ = "Unreadable ListenBrainz state file";
        return;
    }
    if (!document.value("token", std::string{}).empty()) {
        account_ = Account{.server = document.value("server", std::string{}),
                           .token = document.value("token", std::string{}),
                           .user = document.value("user", std::string{})};
    }
    library_only_ = document.value("library_only", false);
    if (const auto pending = document.find("pending");
        pending != document.end() && pending->is_array()) {
        for (const auto& item : *pending) {
            if (item.is_object()) {
                pending_.push_back(listen_from(item));
            }
        }
    }
}

bool ListenBrainz::save_locked() {
    if (blocked_) {
        return false;
    }
    Json document = Json::object();
    document["version"] = 1;
    document["library_only"] = library_only_;
    if (account_) {
        document["server"] = account_->server;
        document["token"] = account_->token;
        document["user"] = account_->user;
    }
    auto pending = Json::array();
    for (const auto& listen : pending_) {
        pending.push_back(listen_json(listen));
    }
    document["pending"] = std::move(pending);
    return write_private_state(state_file_, document.dump());
}

core::Result<void> ListenBrainz::set_account(std::string server, std::string token,
                                             const std::optional<bool> library_only) {
    const auto root = server_root(std::move(server));
    if (!root) {
        return std::unexpected(core::Error{.code = core::ErrorCode::invalid_argument,
                                           .message = "a ListenBrainz server is an http(s) "
                                                      "address, as https://api.listenbrainz.org",
                                           .context = {}});
    }
    std::erase_if(token, [](const char c) { return c == ' ' || c == '\n' || c == '\r'; });
    if (token.empty()) {
        return std::unexpected(core::Error{.code = core::ErrorCode::invalid_argument,
                                           .message = "a ListenBrainz account needs its token",
                                           .context = {}});
    }
    {
        const std::lock_guard guard{mutex_};
        if (blocked_) {
            return std::unexpected(listenbrainz_error(message_));
        }
    }
    // Asked outside the lock: the worker goes on sending meanwhile.
    const auto answer = request(*root, token, "/1/validate-token", nullptr);
    if (!answer.ok()) {
        return std::unexpected(listenbrainz_error("ListenBrainz: " + answer.error()));
    }
    if (!answer.body.is_object() || !answer.body.value("valid", false)) {
        return std::unexpected(core::Error{.code = core::ErrorCode::unauthorized,
                                           .message = "the server did not take this token",
                                           .context = {}});
    }
    auto user = answer.body.value("user_name", std::string{});
    const std::lock_guard guard{mutex_};
    // Another account's unsent listens are not this one's to send.
    if (!account_ || account_->user != user || account_->server != *root) {
        pending_.clear();
    }
    account_ = Account{.server = *root, .token = std::move(token), .user = std::move(user)};
    if (library_only) {
        library_only_ = *library_only;
    }
    auth_failed_ = false;
    one_by_one_ = false;
    failures_ = 0;
    retry_at_ms_ = 0;
    sampler_.reset();
    now_playing_.reset();
    message_ = "Connected";
    if (!save_locked()) {
        return std::unexpected(listenbrainz_error("could not save the ListenBrainz account"));
    }
    return {};
}

core::Result<void> ListenBrainz::set_library_only(const bool on) {
    const std::lock_guard guard{mutex_};
    if (blocked_) {
        return std::unexpected(listenbrainz_error(message_));
    }
    library_only_ = on;
    if (!save_locked()) {
        return std::unexpected(listenbrainz_error("could not save the ListenBrainz state"));
    }
    return {};
}

core::Result<void> ListenBrainz::clear() {
    const std::lock_guard guard{mutex_};
    if (blocked_) {
        return std::unexpected(listenbrainz_error(message_));
    }
    account_.reset();
    pending_.clear();
    now_playing_.reset();
    sampler_.reset();
    message_ = "Signed out; unsent listens dropped";
    if (!save_locked()) {
        return std::unexpected(listenbrainz_error("could not save the ListenBrainz state"));
    }
    return {};
}

ListenBrainz::Status ListenBrainz::status() const {
    const std::lock_guard guard{mutex_};
    return Status{.user = account_ ? account_->user : std::string{},
                  .server = account_ ? account_->server : std::string{},
                  .enabled = account_.has_value() && !auth_failed_,
                  .pending = pending_.size(),
                  .message = message_,
                  .library_only = library_only_};
}

void ListenBrainz::sample_locked(const std::int64_t now_ms, const std::int64_t wall_s) {
    if (blocked_ || !account_) {
        sampler_.reset();
        return;
    }
    auto heard = sampler_.sample(now_ms, wall_s, library_only_);
    if (heard.changed) {
        now_playing_.reset();
    }
    if (heard.now_playing) {
        now_playing_ = std::move(heard.now_playing);
    }
    if (heard.listen) {
        if (pending_.size() >= pending_limit) {
            message_ = "Listen outbox is full";
            return;
        }
        pending_.push_back(std::move(*heard.listen));
        if (!save_locked()) {
            message_ = "Could not save a listen";
        }
    }
}

void ListenBrainz::tick(const std::int64_t now_ms, const std::int64_t wall_s) {
    {
        const std::lock_guard guard{mutex_};
        sample_locked(now_ms, wall_s);
    }
    flush(now_ms);
}

void ListenBrainz::flush(const std::int64_t now_ms) {
    Account account;
    Json submission;
    std::size_t sent = 0;
    bool now_playing = false;
    {
        const std::lock_guard guard{mutex_};
        if (blocked_ || auth_failed_ || !account_ || now_ms < retry_at_ms_) {
            return;
        }
        if (now_playing_) {
            const auto track = *std::exchange(now_playing_, std::nullopt);
            submission =
                Json{{"listen_type", "playing_now"},
                     {"payload", Json::array({{{"track_metadata", track_metadata(track)}}})}};
            now_playing = true;
        } else if (!pending_.empty()) {
            sent = one_by_one_ ? 1U : std::min(pending_.size(), batch_limit);
            auto payload = Json::array();
            for (std::size_t index = 0; index < sent; ++index) {
                const auto& listen = pending_[index];
                payload.push_back(Json{{"listened_at", listen.started},
                                       {"track_metadata", track_metadata(listen.track)}});
            }
            submission =
                Json{{"listen_type", sent == 1U ? "single" : "import"}, {"payload", payload}};
        } else {
            return;
        }
        account = *account_;
    }
    const auto answer = request(account.server, account.token, "/1/submit-listens", &submission);
    if (now_playing) {
        return; // Best effort: a missed "now playing" is not worth a retry.
    }
    const std::lock_guard guard{mutex_};
    // The account changed meanwhile: what was sent was the old one's.
    if (!account_ || account_->token != account.token || account_->server != account.server) {
        return;
    }
    if (answer.status == 401) {
        auth_failed_ = true;
        message_ = "The server no longer takes the token; hand the account over again";
        return;
    }
    if (answer.status == 0 || answer.status == 429 || answer.status >= 500) {
        failures_ = std::min(failures_ + 1, 8);
        retry_at_ms_ = now_ms + (std::int64_t{1} << failures_) * 1'000;
        message_ = "ListenBrainz unavailable; listens queued";
        return;
    }
    if (!answer.ok()) {
        if (sent > 1U) {
            // Which one it refused is not said: they go one by one.
            one_by_one_ = true;
            message_ = "ListenBrainz refused listens; sending them one by one";
            return;
        }
        // Refused for good: dropped, so it does not hold up the rest.
        pending_.pop_front();
        message_ = "Listen refused: " + answer.error();
        static_cast<void>(save_locked());
        return;
    }
    pending_.erase(pending_.begin(),
                   pending_.begin() + static_cast<std::ptrdiff_t>(std::min(sent, pending_.size())));
    if (pending_.empty()) {
        one_by_one_ = false;
    }
    failures_ = 0;
    message_ = sent == 1U ? "Listen submitted" : std::to_string(sent) + " listens submitted";
    if (!save_locked()) {
        message_ = "Could not save a listen's acknowledgement";
    }
}

core::Result<void> ListenBrainz::love(std::optional<std::string> artist,
                                      std::optional<std::string> title,
                                      std::optional<std::string> recording_mbid, const bool loved) {
    Account account;
    {
        const std::lock_guard guard{mutex_};
        if (!account_) {
            return std::unexpected(core::Error{.code = core::ErrorCode::unsupported,
                                               .message = "no ListenBrainz account on this engine",
                                               .context = {}});
        }
        account = *account_;
        if (!artist || !title) {
            // The one playing.
            const auto track = sampler_.playing();
            if (!track || track->artist.empty() || track->title.empty()) {
                return std::unexpected(core::Error{.code = core::ErrorCode::not_found,
                                                   .message = "nothing is playing to love",
                                                   .context = {}});
            }
            artist = track->artist;
            title = track->title;
            if (!recording_mbid && !track->recording_mbid.empty()) {
                recording_mbid = track->recording_mbid;
            }
        }
    }
    Json feedback{{"score", loved ? 1 : 0}};
    if (recording_mbid) {
        const auto ids = musicbrainz_ids(*recording_mbid);
        if (ids.size() != 1U) {
            return std::unexpected(core::Error{.code = core::ErrorCode::invalid_argument,
                                               .message = "not a MusicBrainz recording id",
                                               .context = {}});
        }
        feedback["recording_mbid"] = ids.front();
    } else {
        // Not ListenBrainz's own: a server that matches by name takes it.
        feedback["artist_name"] = *artist;
        feedback["track_name"] = *title;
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
