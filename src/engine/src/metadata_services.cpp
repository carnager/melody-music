// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/metadata_services.hpp"

#include "trackknife/core/posix.hpp"
#include "trackknife/engine/artist_images.hpp"
#include "trackknife/engine/file_work_wire.hpp"
#include "trackknife/engine/job_methods.hpp"
#include "trackknife/musicbrainz/acoustid.hpp"
#include "trackknife/musicbrainz/bandcamp.hpp"
#include "trackknife/musicbrainz/discogs.hpp"
#include "trackknife/musicbrainz/web_service.hpp"
#include "trackknife/persistence/musicbrainz_cache.hpp"

#include <curl/curl.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <fstream>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

extern char** environ;

namespace trackknife::engine {
namespace {

using protocol::Json;

// MusicBrainz requires an identifying User-Agent naming the application --
// the one Trackknife has always sent.
constexpr auto user_agent = "Melody/0.0.1 ( https://github.com/carnager/melody-music )";
// Covers can be large; nothing a lookup needs is larger.
constexpr std::size_t response_limit = 64U * 1024U * 1024U;
constexpr long request_timeout_ms = 30'000;
constexpr long connect_timeout_ms = 10'000;
constexpr auto fingerprint_timeout = std::chrono::seconds{120};

[[nodiscard]] core::Error service_error(const core::ErrorCode code, std::string message) {
    return core::Error{.code = code, .message = std::move(message), .context = {}};
}

struct CollectTarget {
    std::string* body{nullptr};
    std::size_t limit{response_limit};
};

std::size_t collect(char* data, const std::size_t size, const std::size_t count, void* target) {
    auto* into = static_cast<CollectTarget*>(target);
    const auto bytes = size * count;
    if (into->body->size() + bytes > into->limit) {
        return 0; // aborts the transfer
    }
    into->body->append(data, bytes);
    return bytes;
}

struct Transfer {
    const core::CancellationToken* cancellation;
};

int stop_when_cancelled(void* data, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    const auto* transfer = static_cast<Transfer*>(data);
    return transfer->cancellation->is_cancellation_requested() ? 1 : 0;
}

// One HTTPS request: GET, or POST with a form body. Redirects are followed,
// over HTTPS only -- the Cover Art Archive hands images out from archive.org.
// `authorization`, when given, is sent as the Authorization header (curl
// does not send it on to another host a redirect leads to).
// `status`, when given, is told the HTTP status of the answer, and
// `retry_after_seconds` how long the service asked to be left alone (0: it
// did not say).
[[nodiscard]] core::Result<std::string>
perform(const std::string& url, const std::optional<std::string>& form,
        const core::CancellationToken& cancellation, long* status_out = nullptr,
        std::int64_t* retry_after_seconds = nullptr, const std::string& authorization = {},
        const std::size_t max_bytes = response_limit) {
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl{curl_easy_init(), curl_easy_cleanup};
    if (!curl) {
        return std::unexpected(service_error(core::ErrorCode::backend, "curl did not start"));
    }
    std::string body;
    CollectTarget target{.body = &body, .limit = max_bytes};
    Transfer transfer{.cancellation = &cancellation};
    curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
    // Only a MusicBrainz server of one's own is ever asked over HTTP.
    const auto* protocols = url.starts_with("http://") ? "http,https" : "https";
    curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, protocols);
    curl_easy_setopt(curl.get(), CURLOPT_REDIR_PROTOCOLS_STR, protocols);
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, user_agent);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &target);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, request_timeout_ms);
    // A server not taking the connection is asked again soon,
    // not after the whole request's time.
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, connect_timeout_ms);
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, stop_when_cancelled);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &transfer);
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers{nullptr,
                                                                        curl_slist_free_all};
    if (!authorization.empty()) {
        const auto header = "Authorization: " + authorization;
        headers.reset(curl_slist_append(nullptr, header.c_str()));
        curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
    }
    if (form) {
        curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS, form->c_str());
        curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDSIZE, static_cast<long>(form->size()));
    }
    const auto performed = curl_easy_perform(curl.get());
    if (cancellation.is_cancellation_requested()) {
        return std::unexpected(
            service_error(core::ErrorCode::cancelled, "the lookup was cancelled"));
    }
    if (performed != CURLE_OK) {
        return std::unexpected(
            service_error(core::ErrorCode::io, std::string{"the service is unreachable: "} +
                                                   curl_easy_strerror(performed)));
    }
    long status = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
    if (status_out != nullptr) {
        *status_out = status;
    }
    if (retry_after_seconds != nullptr) {
        curl_off_t after = 0;
        curl_easy_getinfo(curl.get(), CURLINFO_RETRY_AFTER, &after);
        *retry_after_seconds = static_cast<std::int64_t>(after);
    }
    // A client error still carries the service's own message, which the
    // tagger shows; only a server that said nothing is an error here.
    if (status >= 500 && body.empty()) {
        return std::unexpected(
            service_error(core::ErrorCode::io, "the service answered " + std::to_string(status)));
    }
    return body;
}

} // namespace

namespace {

// What answers in JSON: MusicBrainz's web service and the archive's listings,
// of a release and of a release group. The archive's images are
// bytes.
[[nodiscard]] bool is_cover_listing(const std::string_view url) {
    for (const std::string_view kind :
         {std::string_view{"https://coverartarchive.org/release/"},
          std::string_view{"https://coverartarchive.org/release-group/"}}) {
        if (url.starts_with(kind)) {
            return url.substr(kind.size()).find('/') == std::string::npos;
        }
    }
    return false;
}

[[nodiscard]] bool answers_json(const std::string_view url) {
    return url.starts_with("https://musicbrainz.org/ws/2/") || is_cover_listing(url) ||
           musicbrainz::is_discogs_api(url);
}

// The service a URL is of, as the tagger names it.
[[nodiscard]] std::string service_name(const std::string_view url) {
    if (url.starts_with("https://musicbrainz.org/")) {
        return "MusicBrainz";
    }
    if (url.starts_with("https://coverartarchive.org/")) {
        return "the Cover Art Archive";
    }
    if (musicbrainz::is_discogs_api(url) || musicbrainz::is_discogs_image(url)) {
        return "Discogs";
    }
    return "Bandcamp";
}

} // namespace

MetadataServices::MetadataServices(std::filesystem::path database, std::filesystem::path state)
    : database_(std::move(database)), key_file_(state / "acoustid.key"),
      discogs_file_(state / "discogs.token"), fanart_file_(state / "fanart.key"),
      server_file_(state / "musicbrainz.server") {}

core::Result<MetadataServices::HttpAnswer>
MetadataServices::https_get(const std::string& url, const core::CancellationToken& cancellation,
                            const std::string& authorization, const std::size_t max_bytes) {
    if (!url.starts_with("https://")) {
        return std::unexpected(
            service_error(core::ErrorCode::invalid_argument, "only HTTPS URLs are fetched"));
    }
    long status = 0;
    auto body =
        perform(url, std::nullopt, cancellation, &status, nullptr, authorization, max_bytes);
    if (!body) {
        return std::unexpected(std::move(body.error()));
    }
    return HttpAnswer{.status = status, .body = std::move(*body)};
}

MetadataServices::Throttle MetadataServices::throttle(const long status,
                                                      const std::int64_t retry_after_seconds,
                                                      const int attempt) {
    constexpr int retries = 2;
    constexpr std::int64_t longest_wait_seconds = 30;
    if (status != 429 && status != 503) {
        return {};
    }
    // Unsaid: 2 s, then 4.
    const auto wait =
        retry_after_seconds > 0 ? retry_after_seconds : std::int64_t{2} << std::min(attempt, 4);
    if (attempt >= retries || wait > longest_wait_seconds) {
        return Throttle{.kind = Throttle::Kind::give_up, .seconds = wait};
    }
    return Throttle{.kind = Throttle::Kind::wait, .seconds = wait};
}

MetadataServices::Throttle MetadataServices::transient(const bool answered, const long status,
                                                       const int attempt) {
    constexpr int retries = 2;
    const bool failed = !answered || status == 500 || status == 502 || status == 504;
    if (!failed) {
        return {};
    }
    if (attempt >= retries) {
        return Throttle{.kind = Throttle::Kind::give_up, .seconds = 0};
    }
    // 1 s, then 3.
    return Throttle{.kind = Throttle::Kind::wait, .seconds = attempt == 0 ? 1 : 3};
}

bool MetadataServices::fetchable(const std::string_view url) {
    // And Bandcamp's album pages and their images, found through
    // a release's MusicBrainz links; and Discogs' interface and
    // images.
    return url.starts_with("https://musicbrainz.org/ws/2/") ||
           url.starts_with("https://coverartarchive.org/") ||
           musicbrainz::is_bandcamp_album_page(url) || musicbrainz::is_bandcamp_image(url) ||
           musicbrainz::is_discogs_api(url) || musicbrainz::is_discogs_image(url);
}

void MetadataServices::pace(std::chrono::steady_clock::time_point& last,
                            const std::chrono::milliseconds interval) {
    std::chrono::steady_clock::time_point dispatch;
    {
        const std::lock_guard guard{pacing_};
        const auto now = std::chrono::steady_clock::now();
        dispatch = std::max(now, last + interval);
        last = dispatch;
    }
    std::this_thread::sleep_until(dispatch);
}

core::Result<std::string> MetadataServices::fetch(const std::string& url,
                                                  const core::CancellationToken& cancellation) {
    if (!fetchable(url)) {
        return std::unexpected(service_error(
            core::ErrorCode::invalid_argument,
            "an engine fetches only MusicBrainz, the Cover Art Archive, Bandcamp's album "
            "pages and Discogs, over HTTPS"));
    }
    // Discogs' interface is asked with the engine's token, and
    // not without one.
    const auto discogs = musicbrainz::is_discogs_api(url) || musicbrainz::is_discogs_image(url);
    std::string authorization;
    if (musicbrainz::is_discogs_api(url)) {
        const auto token = discogs_token();
        if (token.empty()) {
            return std::unexpected(service_error(
                core::ErrorCode::unsupported,
                "Set a Discogs token in Settings → Metadata services to look up releases on "
                "Discogs"));
        }
        authorization = "Discogs token=" + token;
    }
    // A MusicBrainz server of one's own is asked in musicbrainz.org's place, as
    // often as wanted, and nothing it says is kept: it is as quick, and newer.
    const auto server =
        url.starts_with(musicbrainz::web_service_root) ? musicbrainz_server() : std::string{};
    const auto asked =
        server.empty() ? url : server + url.substr(musicbrainz::musicbrainz_origin.size());
    const auto now = static_cast<std::int64_t>(std::time(nullptr));
    // A release's listing of covers, as against one of its images.
    const auto listing = is_cover_listing(url);
    // Cache first: a lookup already made is not made again, and not paced.
    // Only answers are kept -- a cached page that is no JSON where JSON is
    // answered is an error page an older engine kept, and is asked again.
    if (auto cache = persistence::SqliteMusicBrainzResponseCache::open(database_);
        server.empty() && cache) {
        if (auto loaded = cache->load(url, now, musicbrainz::response_cache_ttl_seconds);
            loaded && *loaded) {
            const auto& bytes = **loaded;
            std::string cached{reinterpret_cast<const char*>(bytes.data()), bytes.size()};
            if (!answers_json(url) || cached.starts_with('{')) {
                return cached;
            }
        }
    }
    // Asked to slow down, MusicBrainz is asked again rather than
    // its refusal handed on as if it were an answer.
    long status = 0;
    core::Result<std::string> body = std::unexpected(core::Error{});
    // Waits, or says it was cancelled meanwhile.
    const auto wait = [&cancellation](const std::int64_t seconds) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds{seconds};
        while (std::chrono::steady_clock::now() < until) {
            if (cancellation.is_cancellation_requested()) {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{100});
        }
        return true;
    };
    int failures = 0;
    for (int attempt = 0;; ++attempt) {
        if (discogs) {
            pace(last_discogs_,
                 std::chrono::milliseconds{musicbrainz::discogs_minimum_request_interval_ms});
        } else if (server.empty()) {
            pace(last_musicbrainz_,
                 std::chrono::milliseconds{musicbrainz::minimum_request_interval_ms});
        }
        std::int64_t retry_after = 0;
        status = 0;
        body = perform(asked, std::nullopt, cancellation, &status, &retry_after, authorization);
        // No answer, or a failure on the service's side, is asked
        // again before it is handed on: a lookup is not lost to one dropped
        // connection.
        const bool answered = body.has_value() || status != 0;
        if ((body || body.error().code == core::ErrorCode::io) &&
            !(body && status == 503 && answers_json(url))) {
            const auto again = transient(answered, status, failures);
            if (again.kind == Throttle::Kind::wait) {
                ++failures;
                if (!wait(again.seconds)) {
                    return std::unexpected(
                        service_error(core::ErrorCode::cancelled, "the lookup was cancelled"));
                }
                continue;
            }
        }
        if (!body) {
            return body;
        }
        const auto next = answers_json(url) ? throttle(status, retry_after, attempt) : Throttle{};
        if (next.kind == Throttle::Kind::answer) {
            break;
        }
        if (next.kind == Throttle::Kind::give_up) {
            return std::unexpected(service_error(core::ErrorCode::limit_exceeded,
                                                 service_name(url) + " is busy and asked to wait " +
                                                     std::to_string(next.seconds) +
                                                     " s; try again later"));
        }
        if (!wait(next.seconds)) {
            return std::unexpected(
                service_error(core::ErrorCode::cancelled, "the lookup was cancelled"));
        }
    }
    // The archive says a release has no covers with a 404 page: as a listing,
    // that is an empty one -- the answer, not an error.
    if (listing && status == 404) {
        *body = R"({"images":[]})";
        status = 200;
    }
    if (status >= 200 && status < 300) {
        if (auto cache = persistence::SqliteMusicBrainzResponseCache::open(database_);
            server.empty() && cache) {
            static_cast<void>(cache->store(url, *body, now, musicbrainz::response_cache_ttl_seconds,
                                           musicbrainz::response_cache_maximum_entries));
        }
    } else if (url.starts_with("https://coverartarchive.org/")) {
        // The archive's other errors are pages, not answers the tagger can show.
        return std::unexpected(
            service_error(status == 404 ? core::ErrorCode::not_found : core::ErrorCode::io,
                          "the Cover Art Archive answered " + std::to_string(status)));
    } else if (discogs && status == 401) {
        return std::unexpected(
            service_error(core::ErrorCode::unsupported,
                          "Discogs did not accept the token set in Settings → Metadata services"));
    } else if (!url.starts_with("https://musicbrainz.org/")) {
        return std::unexpected(
            service_error(status == 404 ? core::ErrorCode::not_found : core::ErrorCode::io,
                          service_name(url) + " answered " + std::to_string(status)));
    }
    return body;
}

core::Result<MetadataServices::Fingerprint>
MetadataServices::fingerprint(const std::string& raw_path,
                              const core::CancellationToken& cancellation) {
    std::array<int, 2> output{-1, -1};
    if (core::pipe_cloexec(output.data()) != 0) {
        return std::unexpected(service_error(core::ErrorCode::backend, "could not run fpcalc"));
    }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, output[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    std::string program = "fpcalc";
    std::string json = "-json";
    auto path = raw_path;
    std::array<char*, 4> arguments{program.data(), json.data(), path.data(), nullptr};
    pid_t child = 0;
    const auto spawned =
        posix_spawnp(&child, program.c_str(), &actions, nullptr, arguments.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    ::close(output[1]);
    if (spawned != 0) {
        ::close(output[0]);
        return std::unexpected(service_error(
            core::ErrorCode::unsupported, "fpcalc (chromaprint) is not installed on the engine's "
                                          "machine"));
    }
    std::string text;
    std::array<char, 4096> buffer{};
    const auto deadline = std::chrono::steady_clock::now() + fingerprint_timeout;
    bool stopped = false;
    while (true) {
        if (cancellation.is_cancellation_requested() ||
            std::chrono::steady_clock::now() > deadline) {
            ::kill(child, SIGKILL);
            stopped = true;
            break;
        }
        pollfd readable{.fd = output[0], .events = POLLIN, .revents = 0};
        if (::poll(&readable, 1, 200) <= 0) {
            continue;
        }
        const auto read = ::read(output[0], buffer.data(), buffer.size());
        if (read <= 0) {
            break;
        }
        text.append(buffer.data(), static_cast<std::size_t>(read));
    }
    ::close(output[0]);
    int status = 0;
    while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }
    if (stopped) {
        return std::unexpected(
            service_error(core::ErrorCode::cancelled, "fingerprinting was stopped"));
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        return std::unexpected(
            service_error(core::ErrorCode::backend, "fpcalc could not fingerprint the file"));
    }
    const auto parsed = Json::parse(text, nullptr, false);
    const auto duration = parsed.is_object() ? parsed.value("duration", 0.0) : 0.0;
    auto fingerprint = parsed.is_object() ? parsed.value("fingerprint", std::string{}) : "";
    if (duration < 1.0 || fingerprint.empty()) {
        return std::unexpected(
            service_error(core::ErrorCode::backend, "fpcalc produced no usable fingerprint"));
    }
    return Fingerprint{.duration_seconds = static_cast<std::size_t>(duration),
                       .fingerprint = std::move(fingerprint)};
}

core::Result<std::string>
MetadataServices::acoustid_lookup(const Fingerprint& fingerprint,
                                  const core::CancellationToken& cancellation) {
    const auto key = acoustid_key();
    if (key.empty()) {
        return std::unexpected(
            service_error(core::ErrorCode::unsupported,
                          "Set an AcoustID client key in Settings → Metadata services before "
                          "identifying by audio fingerprint"));
    }
    auto body = musicbrainz::build_acoustid_lookup_body(key, fingerprint.duration_seconds,
                                                        fingerprint.fingerprint);
    if (!body) {
        return std::unexpected(std::move(body.error()));
    }
    // Below AcoustID's three requests a second.
    pace(last_acoustid_,
         std::chrono::milliseconds{musicbrainz::acoustid_minimum_request_interval_ms});
    return perform(std::string{musicbrainz::acoustid_lookup_url}, *body, cancellation);
}

std::string MetadataServices::secret(const std::filesystem::path& file) {
    const std::lock_guard guard{key_mutex_};
    std::ifstream input{file};
    std::string key;
    std::getline(input, key);
    return key;
}

std::string MetadataServices::acoustid_key() { return secret(key_file_); }

bool MetadataServices::has_acoustid_key() { return !acoustid_key().empty(); }

core::Result<void> MetadataServices::set_acoustid_key(const std::string& key) {
    return keep_secret(key_file_, key);
}

std::string MetadataServices::discogs_token() { return secret(discogs_file_); }

bool MetadataServices::has_discogs_token() { return !discogs_token().empty(); }

core::Result<void> MetadataServices::set_discogs_token(const std::string& token) {
    return keep_secret(discogs_file_, token);
}

std::string MetadataServices::fanart_key() { return secret(fanart_file_); }

bool MetadataServices::has_fanart_key() { return !fanart_key().empty(); }

core::Result<void> MetadataServices::set_fanart_key(const std::string& key) {
    return keep_secret(fanart_file_, key);
}

std::string MetadataServices::musicbrainz_server() { return secret(server_file_); }

core::Result<void> MetadataServices::set_musicbrainz_server(const std::string& address) {
    auto server = musicbrainz::server_address(address);
    if (!server) {
        return std::unexpected(std::move(server.error()));
    }
    return keep_secret(server_file_, *server);
}

core::Result<void> MetadataServices::keep_secret(const std::filesystem::path& file,
                                                 const std::string& key) {
    const std::lock_guard guard{key_mutex_};
    std::error_code ignored;
    if (key.empty()) {
        std::filesystem::remove(file, ignored);
        return {};
    }
    // Readable by its owner only, like the engine's password.
    const auto partial = file.string() + ".partial";
    const auto descriptor = ::open(partial.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (descriptor < 0) {
        return std::unexpected(service_error(core::ErrorCode::io, "could not keep the key"));
    }
    const auto line = key + "\n";
    const auto written = ::write(descriptor, line.data(), line.size());
    ::close(descriptor);
    if (written != static_cast<ssize_t>(line.size())) {
        return std::unexpected(service_error(core::ErrorCode::io, "could not keep the key"));
    }
    std::filesystem::rename(partial, file, ignored);
    if (ignored) {
        return std::unexpected(service_error(core::ErrorCode::io, "could not keep the key"));
    }
    return {};
}

void register_metadata_service_jobs(JobCatalog& jobs, MetadataServices& services) {
    const auto encoded_body = [](const std::string& body) {
        return Json{{"result", {{"body", protocol::encode_raw_path(body)}}}};
    };
    jobs.on("musicbrainz.fetch",
            [&services, encoded_body](const Json& params) -> core::Result<JobRegistry::Work> {
                const auto url = params.value("url", std::string{});
                if (!MetadataServices::fetchable(url)) {
                    return core::fail(core::ErrorCode::invalid_argument,
                                      "an engine fetches only MusicBrainz, the Cover Art "
                                      "Archive, Bandcamp's album pages and Discogs, over HTTPS",
                                      {{.key = "param", .value = "url"}});
                }
                return [&services, url, encoded_body](const core::CancellationToken& token,
                                                      const JobRegistry::Reporter&) {
                    auto body = services.fetch(url, token);
                    return body ? encoded_body(*body) : Json{{"error", wire::encode(body.error())}};
                };
            });
    jobs.on(
        "acoustid.fingerprint", [&services](const Json& params) -> core::Result<JobRegistry::Work> {
            const auto encoded = params.value("path", std::string{});
            auto raw_path = protocol::decode_raw_path(encoded);
            if (encoded.empty() || !raw_path) {
                return core::fail(core::ErrorCode::invalid_argument, "an encoded path is required",
                                  {{.key = "param", .value = "path"}});
            }
            return [&services, path = std::move(*raw_path)](const core::CancellationToken& token,
                                                            const JobRegistry::Reporter&) {
                auto fingerprint = services.fingerprint(path, token);
                if (!fingerprint) {
                    return Json{{"error", wire::encode(fingerprint.error())}};
                }
                return Json{{"result",
                             {{"duration_seconds", fingerprint->duration_seconds},
                              {"fingerprint", fingerprint->fingerprint}}}};
            };
        });
    jobs.on("acoustid.lookup",
            [&services, encoded_body](const Json& params) -> core::Result<JobRegistry::Work> {
                MetadataServices::Fingerprint fingerprint{
                    .duration_seconds = params.value("duration_seconds", std::size_t{0}),
                    .fingerprint = params.value("fingerprint", std::string{})};
                if (fingerprint.duration_seconds == 0U || fingerprint.fingerprint.empty()) {
                    return core::fail(core::ErrorCode::invalid_argument,
                                      "a duration and a fingerprint are required",
                                      {{.key = "param", .value = "fingerprint"}});
                }
                return [&services, fingerprint = std::move(fingerprint), encoded_body](
                           const core::CancellationToken& token, const JobRegistry::Reporter&) {
                    auto body = services.acoustid_lookup(fingerprint, token);
                    return body ? encoded_body(*body) : Json{{"error", wire::encode(body.error())}};
                };
            });
}

void register_metadata_service_methods(protocol::Dispatcher& dispatcher, MetadataServices& services,
                                       ArtistImages* artist_images) {
    const auto status_json = [&services, artist_images] {
        Json answer{{"acoustid", services.has_acoustid_key()},
                    {"discogs", services.has_discogs_token()},
                    {"fanart", services.has_fanart_key()},
                    {"musicbrainz_server", services.musicbrainz_server()}};
        if (artist_images != nullptr) {
            answer["artist_image_fetch"] = artist_images->fetches_missing();
            answer["artist_image_store"] = artist_images->store_in_library();
            answer["artist_image_location"] =
                artist_image_location_name(artist_images->storage_location());
        } else {
            answer["artist_image_fetch"] = false;
            answer["artist_image_store"] = false;
            answer["artist_image_location"] =
                artist_image_location_name(ArtistImageLocation::artist_folder);
        }
        return answer;
    };
    dispatcher.on(
        "metadata_services.set",
        [&services, artist_images, status_json](const Json& params) -> core::Result<Json> {
            const auto key = params.find("acoustid_client_key");
            const auto token = params.find("discogs_token");
            const auto fanart = params.find("fanart_key");
            const auto server = params.find("musicbrainz_server");
            const auto fetch = params.find("artist_image_fetch");
            const auto store = params.find("artist_image_store");
            const auto location = params.find("artist_image_location");
            const auto given_str = [&params](const Json::const_iterator found) {
                return found != params.end() && found->is_string();
            };
            const auto given_bool = [&params](const Json::const_iterator found) {
                return found != params.end() && found->is_boolean();
            };
            if (!given_str(key) && !given_str(token) && !given_str(fanart) && !given_str(server) &&
                !given_bool(fetch) && !given_bool(store) && !given_str(location)) {
                return core::fail(core::ErrorCode::invalid_argument,
                                  "at least one metadata service setting is required",
                                  {{.key = "param", .value = "acoustid_client_key"}});
            }
            std::optional<ArtistImageLocation> parsed_location;
            if (given_str(location)) {
                parsed_location = parse_artist_image_location(location->get<std::string>());
                if (!parsed_location) {
                    return core::fail(core::ErrorCode::invalid_argument,
                                      "artist_image_location must be artist-folder or "
                                      "library-hidden",
                                      {{.key = "param", .value = "artist_image_location"}});
                }
            }
            if (given_str(key)) {
                if (auto kept = services.set_acoustid_key(key->get<std::string>()); !kept) {
                    return std::unexpected(std::move(kept.error()));
                }
            }
            if (given_str(token)) {
                if (auto kept = services.set_discogs_token(token->get<std::string>()); !kept) {
                    return std::unexpected(std::move(kept.error()));
                }
            }
            if (given_str(fanart)) {
                if (auto kept = services.set_fanart_key(fanart->get<std::string>()); !kept) {
                    return std::unexpected(std::move(kept.error()));
                }
            }
            if (given_str(server)) {
                if (auto kept = services.set_musicbrainz_server(server->get<std::string>());
                    !kept) {
                    return std::unexpected(std::move(kept.error()));
                }
            }
            if (artist_images != nullptr && given_bool(store)) {
                if (auto kept = artist_images->set_store_in_library(store->get<bool>()); !kept) {
                    return std::unexpected(std::move(kept.error()));
                }
            }
            if (artist_images != nullptr && parsed_location) {
                if (auto kept = artist_images->set_storage_location(*parsed_location); !kept) {
                    return std::unexpected(std::move(kept.error()));
                }
            }
            if (artist_images != nullptr && given_bool(fetch)) {
                if (auto kept = artist_images->set_fetches_missing(fetch->get<bool>()); !kept) {
                    return std::unexpected(std::move(kept.error()));
                }
            }
            // A service with a key now may know the photos still missing.
            if (artist_images != nullptr && (given_str(token) || given_str(fanart))) {
                artist_images->look_again();
            }
            return status_json();
        });
    dispatcher.on("metadata_services.status",
                  [status_json](const Json&) -> core::Result<Json> { return status_json(); });
}

} // namespace trackknife::engine
