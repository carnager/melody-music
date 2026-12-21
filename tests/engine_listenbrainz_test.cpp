// SPDX-License-Identifier: GPL-3.0-only

// The engine's ListenBrainz: what it plays is submitted with no window open,
// listens wait while the server is away, the library's MusicBrainz ids go
// with them, and the account outlives a restart -- against a fake server on
// a local port, with the listening clock driven by the test.

#include "recording_audition.hpp"
#include "test_checks.hpp"
#include "trackknife/core/posix.hpp"
#include "trackknife/engine/listenbrainz.hpp"
#include "trackknife/engine/local_catalogue.hpp"
#include "trackknife/engine/player.hpp"
#include "trackknife/protocol/message.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace engine = trackknife::engine;
namespace core = trackknife::core;
using checks::require;
using trackknife::protocol::Json;

struct Request final {
    std::string path;
    std::string authorization;
    Json body;
};

// A ListenBrainz server, as far as the engine can tell: JSON in, JSON out,
// a token in the Authorization header.
class FakeListenBrainz final {
  public:
    FakeListenBrainz() {
        listener_ = core::socket_cloexec(AF_INET, SOCK_STREAM, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        require(::bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
                    ::listen(listener_, 8) == 0,
                "the fake server listens");
        socklen_t length = sizeof(address);
        ::getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &length);
        port_ = ntohs(address.sin_port);
        worker_ = std::thread{[this] { serve(); }};
    }
    FakeListenBrainz(const FakeListenBrainz&) = delete;
    FakeListenBrainz& operator=(const FakeListenBrainz&) = delete;
    ~FakeListenBrainz() {
        running_.store(false);
        ::shutdown(listener_, SHUT_RDWR);
        ::close(listener_);
        worker_.join();
    }
    // Given with a trailing slash, as people paste it.
    [[nodiscard]] std::string server() const {
        return "http://127.0.0.1:" + std::to_string(port_) + "/";
    }
    void before_validation(std::function<void()> action) {
        const std::lock_guard guard{mutex_};
        validating_ = std::move(action);
    }
    void go_down(const bool down) { down_.store(down); }
    [[nodiscard]] std::vector<Request> requests() {
        const std::lock_guard guard{mutex_};
        return requests_;
    }
    [[nodiscard]] std::vector<Request> submissions(const std::string& type) {
        std::vector<Request> found;
        for (auto& request : requests()) {
            if (request.path == "/1/submit-listens" &&
                request.body.value("listen_type", std::string{}) == type) {
                found.push_back(std::move(request));
            }
        }
        return found;
    }

  private:
    void serve() {
        while (running_.load()) {
            const auto connection = core::accept_cloexec(listener_);
            if (connection < 0) {
                continue;
            }
            std::string text;
            std::array<char, 4096> buffer{};
            std::size_t wanted = std::string::npos;
            while (true) {
                const auto received = ::recv(connection, buffer.data(), buffer.size(), 0);
                if (received <= 0) {
                    break;
                }
                text.append(buffer.data(), static_cast<std::size_t>(received));
                const auto head = text.find("\r\n\r\n");
                if (head != std::string::npos && wanted == std::string::npos) {
                    const auto at = text.find("Content-Length: ");
                    wanted = head + 4U +
                             (at != std::string::npos ? std::stoul(text.substr(at + 16U)) : 0U);
                }
                if (wanted != std::string::npos && text.size() >= wanted) {
                    break;
                }
            }
            Request request;
            const auto first_space = text.find(' ');
            request.path =
                text.substr(first_space + 1U, text.find(' ', first_space + 1U) - first_space - 1U);
            if (const auto at = text.find("Authorization: "); at != std::string::npos) {
                request.authorization = text.substr(at + 15U, text.find("\r\n", at) - at - 15U);
            }
            request.body = Json::parse(text.substr(text.find("\r\n\r\n") + 4U), nullptr, false);
            {
                const std::lock_guard guard{mutex_};
                requests_.push_back(request);
            }
            std::string status = "200 OK";
            std::string answer = R"({"status":"ok"})";
            if (request.path == "/1/validate-token") {
                std::function<void()> action;
                {
                    const std::lock_guard guard{mutex_};
                    action = std::exchange(validating_, {});
                }
                if (action) {
                    action();
                }
                answer = request.authorization == "Token good-token"
                             ? R"({"code":200,"valid":true,"user_name":"listener"})"
                             : R"({"code":200,"valid":false,"message":"Invalid token"})";
            } else if (request.path == "/1/submit-listens" &&
                       request.body.value("listen_type", std::string{}) != "playing_now") {
                if (down_.load()) {
                    status = "503 Service Unavailable";
                    answer = "{}";
                } else {
                    // A listen named "Refused" is one this server will not take.
                    for (const auto& listen : request.body.value("payload", Json::array())) {
                        if (listen["track_metadata"].value("track_name", std::string{}) ==
                            "Refused") {
                            status = "400 Bad Request";
                            answer = R"({"code":400,"error":"refused by the fake"})";
                        }
                    }
                }
            }
            std::string response = "HTTP/1.1 " + status;
            response += "\r\nContent-Type: application/json\r\nContent-Length: ";
            response += std::to_string(answer.size());
            response += "\r\nConnection: close\r\n\r\n";
            response += answer;
            static_cast<void>(::send(connection, response.data(), response.size(), MSG_NOSIGNAL));
            ::close(connection);
        }
    }

    int listener_{-1};
    std::uint16_t port_{0};
    std::atomic_bool running_{true};
    std::atomic_bool down_{false};
    std::mutex mutex_;
    std::function<void()> validating_;
    std::vector<Request> requests_;
    std::thread worker_;
};

void materialize(const std::filesystem::path& fixtures, const char* name,
                 const std::filesystem::path& into) {
    std::ifstream input{fixtures / name};
    require(input.good(), "the fixture opens");
    std::string base64((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    std::erase(base64, '\n');
    const auto decoded = trackknife::protocol::decode_raw_path(base64);
    require(decoded.has_value(), "the fixture decodes");
    std::filesystem::create_directories(into.parent_path());
    std::ofstream output{into, std::ios::binary};
    output.write(decoded->data(), static_cast<std::streamsize>(decoded->size()));
}

[[nodiscard]] engine::QueueEntry entry(const std::string& path, const std::string& title) {
    engine::QueueEntry made;
    made.source.raw_path = path;
    made.duration_ms = 200'000;
    made.title = title;
    made.group.artist = "Artist";
    made.group.album = "Album";
    return made;
}

} // namespace

int main(const int argc, char** argv) {
    require(argc == 2, "usage: engine_listenbrainz_test <fixture-dir>");
    const std::filesystem::path fixtures{argv[1]};
    const auto directory = std::filesystem::temp_directory_path() /
                           ("melody-listenbrainz-" + core::StableId::random().to_string());
    std::filesystem::create_directories(directory);
    const auto state_file = directory / "listenbrainz.json";
    engine::LocalCatalogue catalogue{directory / "library.sqlite"};
    require(catalogue.prepare().has_value(), "the catalogue opens");
    auto player = engine::Player::create_without_audio();
    trackknife::testing::RecordingAudition audition;
    require(player->set_output(&audition).has_value(), "the player plays on the test's output");
    FakeListenBrainz fake;

    // Plays the queue's `title` for 130 seconds, from `from` on the test's clock.
    const auto listen = [&](engine::ListenBrainz& to, const engine::QueueEntry& played,
                            const std::int64_t from) {
        require(player->play_entry(played.entry_id).has_value(), "a track plays");
        for (std::int64_t second = 0; second <= 130; ++second) {
            audition.advance_to(second * 1'000);
            to.tick((from + second) * 1'000, 1'800'000'000 + from + second);
        }
    };

    const auto song = entry("/music/elsewhere/song.flac", "Song");
    player->replace_queue({song});
    {
        engine::ListenBrainz listenbrainz{*player, catalogue, state_file};
        require(!listenbrainz.status().enabled, "nothing is sent before an account is handed over");
        const auto wrong = listenbrainz.set_account(fake.server(), "bad-token");
        require(!wrong && wrong.error().message.find("bad-token") == std::string::npos,
                "a token the server does not take is refused, without saying it");
        require(!listenbrainz.set_account("listenbrainz.org", "good-token"),
                "a server is an http(s) address");
        require(!std::filesystem::exists(state_file), "and nothing refused is kept");
        require(listenbrainz.set_account(fake.server(), " good-token\n").has_value(),
                "an account is handed over, the token as pasted");
        const auto status = listenbrainz.status();
        require(status.user == "listener" && status.enabled &&
                    status.server == fake.server().substr(0, fake.server().size() - 1U),
                "as the user the server says, at its root");
        struct stat file{};
        require(::stat(state_file.c_str(), &file) == 0 && (file.st_mode & 0777) == 0600,
                "kept where only its owner can read it");

        // The server is away when the listen completes: it waits.
        fake.go_down(true);
        listen(listenbrainz, song, 0);
        require(fake.submissions("playing_now").size() == 1U, "now playing is said once");
        require(listenbrainz.status().pending == 1U, "the listen waits while the server is away");

        fake.go_down(false);
        for (std::int64_t second = 131; second <= 400 && listenbrainz.status().pending > 0U;
             ++second) {
            listenbrainz.tick(second * 1'000, 1'800'000'000 + second);
        }
        require(listenbrainz.status().pending == 0U, "and is sent once it is back");
        const auto sent = fake.submissions("single");
        require(!sent.empty() && sent.back().authorization == "Token good-token", "with the token");
        const auto& one = sent.back().body["payload"][0];
        require(one["listened_at"] == 1'800'000'000, "dated when it started");
        const auto& metadata = one["track_metadata"];
        require(metadata["artist_name"] == "Artist" && metadata["track_name"] == "Song" &&
                    metadata["release_name"] == "Album" &&
                    metadata["additional_info"]["duration_ms"] == 200'000 &&
                    !metadata["additional_info"].contains("recording_mbid"),
                "as what it was queued as, with no ids it does not have");
        listenbrainz.stop();
    }

    // The account outlives the engine; love goes for the track playing.
    {
        engine::ListenBrainz again{*player, catalogue, state_file};
        require(again.status().user == "listener" && again.status().enabled,
                "a restarted engine keeps its account");
        require(again.love(std::nullopt, std::nullopt, std::nullopt, true).has_value(),
                "the playing track is loved");
        const auto loved = fake.requests().back();
        require(loved.path == "/1/feedback/recording-feedback" && loved.body["score"] == 1 &&
                    loved.body["artist_name"] == "Artist" && loved.body["track_name"] == "Song",
                "by name, having no id");
        require(again
                    .love(std::string{"A"}, std::string{"B"},
                          std::string{"AAAAAAAA-1111-1111-1111-111111111111"}, false)
                    .has_value(),
                "another, by its recording");
        const auto unloved = fake.requests().back().body;
        require(unloved["recording_mbid"] == "aaaaaaaa-1111-1111-1111-111111111111" &&
                    unloved["score"] == 0 && !unloved.contains("artist_name"),
                "unloved by its id alone");
        require(!again.love(std::string{"A"}, std::string{"B"}, std::string{"nonsense"}, true),
                "not with an id that is none");
        require(again.clear().has_value() && !again.status().enabled,
                "and forgetting the account stops it");
    }

    // One submission queue for the account, independent listening time.
    {
        auto other = engine::Player::create_without_audio();
        trackknife::testing::RecordingAudition elsewhere;
        require(other->set_output(&elsewhere).has_value(), "other output");
        const auto track = entry("/music/elsewhere/another.flac", "Another");
        other->replace_queue({track});
        engine::ListenBrainz shared{*player, catalogue, directory / "shared.json"};
        shared.add_player("kitchen", *other, catalogue);
        require(shared.set_account(fake.server(), "good-token").has_value(), "shared account");
        require(player->play_entry(song.entry_id).has_value() &&
                    other->play_entry(track.entry_id).has_value(),
                "two simultaneous listens");
        require(
            shared.love(std::nullopt, std::nullopt, std::nullopt, true, "kitchen").has_value() &&
                fake.requests().back().body["track_name"] == "Another",
            "love targets the controlled playback");
        require(!shared.love(std::nullopt, std::nullopt, std::nullopt, true, "unknown"),
                "an unknown playback never loves the main track");
        fake.go_down(true);
        for (std::int64_t second = 0; second <= 130; ++second) {
            audition.advance_to(second * 1000);
            elsewhere.advance_to(second * 1000);
            shared.tick(second * 1000, 1'800'000'000 + second);
        }
        require(shared.status().pending == 2U, "one listen per playback");
        fake.go_down(false);
    }

    // The library's tracks, with their MusicBrainz ids, and only them when
    // asked.
    {
        const auto music = directory / "music";
        materialize(fixtures, "rich-metadata-flac.b64", music / "Album" / "01.flac");
        require(catalogue.add_root(music.string()).has_value(), "a music folder is added");
        trackknife::persistence::LibraryScanProgress progress;
        require(catalogue.scan({}, progress).has_value(), "and scanned");
        engine::ListenBrainz only{*player, catalogue, directory / "only.json"};
        require(only.set_account(fake.server(), "good-token", true).has_value() &&
                    only.status().library_only,
                "an account handed over for the library only");

        player->replace_queue({song});
        const auto before = fake.requests().size();
        listen(only, song, 0);
        require(fake.requests().size() == before && only.status().pending == 0U,
                "a file outside the library is not submitted, nor said to be playing");

        const auto kept = entry((music / "Album" / "01.flac").string(), "Queued as");
        player->replace_queue({kept});
        listen(only, kept, 1'000);
        const auto sent = fake.submissions("single");
        const auto& metadata = sent.back().body["payload"][0]["track_metadata"];
        const auto& info = metadata["additional_info"];
        require(metadata["track_name"] == "Metadata Fixture" &&
                    info["recording_mbid"] == "11111111-1111-1111-1111-111111111111" &&
                    info["release_mbid"] == "33333333-3333-3333-3333-333333333333" &&
                    info["artist_mbids"] == Json::array({"55555555-5555-5555-5555-555555555555",
                                                         "66666666-6666-6666-6666-666666666666"}),
                "the library's track goes by its tags and MusicBrainz ids");
        only.stop();
    }

    // Many waiting are sent together; one the server refuses is dropped
    // alone, the rest still sent.
    {
        engine::ListenBrainz batch{*player, catalogue, directory / "batch.json"};
        require(batch.set_account(fake.server(), "good-token").has_value(), "an account");
        const auto first = entry("/music/elsewhere/one.flac", "One");
        const auto refused = entry("/music/elsewhere/refused.flac", "Refused");
        const auto third = entry("/music/elsewhere/three.flac", "Three");
        player->replace_queue({first, refused, third});
        fake.go_down(true);
        listen(batch, first, 0);
        listen(batch, refused, 1'000);
        listen(batch, third, 2'000);
        require(batch.status().pending == 3U, "three listens wait");
        fake.go_down(false);
        const auto imports_before = fake.submissions("import").size();
        for (std::int64_t second = 3'000; second <= 3'600 && batch.status().pending > 0U;
             ++second) {
            batch.tick(second * 1'000, 1'800'003'000 + second);
        }
        require(batch.status().pending == 0U, "the outbox empties");
        require(fake.submissions("import").size() == imports_before + 1U,
                "they were offered together first");
        std::vector<std::string> taken;
        for (const auto& single : fake.submissions("single")) {
            taken.push_back(single.body["payload"][0]["track_metadata"]["track_name"]);
        }
        require(taken.size() >= 3U && taken[taken.size() - 3U] == "One" &&
                    taken[taken.size() - 2U] == "Refused" && taken.back() == "Three",
                "then one by one, in order");
        require(batch.status().message == "Listen submitted", "and the last one was taken");
        batch.stop();
    }

    {
        const auto file = directory / "delayed.json";
        engine::ListenBrainz delayed{*player, catalogue, file};
        require(delayed.set_account(fake.server(), "good-token").has_value(), "connected");
        fake.before_validation([&delayed] {
            require(delayed.clear().has_value(), "the account is removed while the server checks");
        });
        const auto late = delayed.set_account(fake.server(), "good-token");
        require(!late && late.error().code == core::ErrorCode::conflict &&
                    !delayed.status().enabled,
                "a late token check cannot undo a sign-out");
        engine::ListenBrainz restarted{*player, catalogue, file};
        require(!restarted.status().enabled, "the account stays forgotten after restart");
    }
    std::filesystem::remove_all(directory);
    std::cout << "engine listenbrainz: 4 scenarios\n";
    return EXIT_SUCCESS;
}
