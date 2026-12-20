// SPDX-License-Identifier: GPL-3.0-only

// The engine's Last.fm: what it plays is scrobbled with no window open, love
// works for any client, and the session outlives a restart -- against a fake
// Last.fm on a local port, with the listening clock driven by the test.

#include "recording_audition.hpp"
#include "test_checks.hpp"
#include "trackknife/core/posix.hpp"
#include "trackknife/engine/lastfm.hpp"
#include "trackknife/engine/local_catalogue.hpp"
#include "trackknife/engine/player.hpp"
#include "trackknife/protocol/message.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace engine = trackknife::engine;
namespace core = trackknife::core;
using trackknife::testing::RecordingAudition;

using checks::require;

[[nodiscard]] std::string url_decoded(const std::string& text) {
    std::string decoded;
    for (std::size_t index = 0; index < text.size(); ++index) {
        if (text[index] == '+') {
            decoded.push_back(' ');
        } else if (text[index] == '%' && index + 2U < text.size()) {
            decoded.push_back(
                static_cast<char>(std::stoi(text.substr(index + 1U, 2U), nullptr, 16)));
            index += 2U;
        } else {
            decoded.push_back(text[index]);
        }
    }
    return decoded;
}

// Last.fm, as far as the engine can tell: form posts in, JSON out.
class FakeLastFm final {
  public:
    FakeLastFm() {
        listener_ = trackknife::core::socket_cloexec(AF_INET, SOCK_STREAM, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        require(::bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
                    ::listen(listener_, 8) == 0,
                "the fake Last.fm listens");
        socklen_t length = sizeof(address);
        ::getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &length);
        port_ = ntohs(address.sin_port);
        worker_ = std::thread{[this] { serve(); }};
    }
    ~FakeLastFm() {
        running_.store(false);
        ::shutdown(listener_, SHUT_RDWR);
        ::close(listener_);
        worker_.join();
    }
    [[nodiscard]] std::string endpoint() const {
        return "http://127.0.0.1:" + std::to_string(port_) + "/2.0/";
    }
    void next_scrobble(std::function<std::string()> reply) {
        const std::lock_guard guard{mutex_};
        reply_ = std::move(reply);
    }
    void refuse_scrobbles(const bool refuse) { refuse_.store(refuse); }
    [[nodiscard]] std::vector<std::map<std::string, std::string>> requests() {
        const std::lock_guard guard{mutex_};
        return requests_;
    }

  private:
    void serve() {
        while (running_.load()) {
            const auto connection = trackknife::core::accept_cloexec(listener_);
            if (connection < 0) {
                continue;
            }
            std::string request;
            std::array<char, 4096> buffer{};
            std::size_t wanted = std::string::npos;
            while (true) {
                const auto received = ::recv(connection, buffer.data(), buffer.size(), 0);
                if (received <= 0) {
                    break;
                }
                request.append(buffer.data(), static_cast<std::size_t>(received));
                const auto head = request.find("\r\n\r\n");
                if (head != std::string::npos && wanted == std::string::npos) {
                    const auto at = request.find("Content-Length: ");
                    wanted = head + 4U +
                             (at != std::string::npos ? std::stoul(request.substr(at + 16U)) : 0U);
                }
                if (wanted != std::string::npos && request.size() >= wanted) {
                    break;
                }
            }
            std::map<std::string, std::string> params;
            std::string body = request.substr(request.find("\r\n\r\n") + 4U);
            // A read is a GET: its parameters are the URL's.
            if (request.starts_with("GET ")) {
                const auto line = request.substr(4U, request.find(' ', 4U) - 4U);
                const auto query = line.find('?');
                body = query == std::string::npos ? std::string{} : line.substr(query + 1U);
                params["http"] = "GET";
            }
            std::size_t start = 0;
            while (start < body.size()) {
                auto end = body.find('&', start);
                if (end == std::string::npos) {
                    end = body.size();
                }
                const auto pair = body.substr(start, end - start);
                const auto equals = pair.find('=');
                params[url_decoded(pair.substr(0, equals))] = url_decoded(pair.substr(equals + 1U));
                start = end + 1U;
            }
            {
                const std::lock_guard guard{mutex_};
                requests_.push_back(params);
            }
            std::string status = "200 OK";
            std::string answer = "{}";
            if (params["method"] == "track.getSimilar") {
                answer = params["artist"] == "Nobody" ? R"({"error":6,"message":"Track not found"})"
                                                      : R"({"similartracks":{"track":[
                                   {"name":"First","artist":{"name":"A & B"}},
                                   {"name":"","artist":{"name":"Untitled"}},
                                   {"name":"Second","artist":{"name":"C"}}]}})";
            } else if (params["method"] == "user.getLovedTracks") {
                // One track only: Last.fm answers it as an object.
                answer = R"({"lovedtracks":{"track":{"name":"Only","artist":{"name":"D"}}}})";
            } else if (params["method"] == "track.scrobble") {
                std::function<std::string()> reply;
                {
                    const std::lock_guard guard{mutex_};
                    reply = std::exchange(reply_, {});
                }
                if (reply) {
                    answer = reply();
                } else if (refuse_.load()) {
                    status = "503 Service Unavailable";
                } else {
                    answer = R"({"scrobbles":{"@attr":{"accepted":1,"ignored":0}}})";
                }
            }
            std::string response = "HTTP/1.1 ";
            response += status;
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
    std::atomic_bool refuse_{false};
    std::mutex mutex_;
    std::function<std::string()> reply_;
    std::vector<std::map<std::string, std::string>> requests_;
    std::thread worker_;
};

[[nodiscard]] std::size_t count_of(const std::vector<std::map<std::string, std::string>>& requests,
                                   const std::string& method) {
    std::size_t count = 0U;
    for (const auto& request : requests) {
        count += request.count("method") && request.at("method") == method ? 1U : 0U;
    }
    return count;
}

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

const engine::LastFm::Session session{.api_key = std::string(32U, 'k'),
                                      .secret = std::string(32U, 's'),
                                      .session_key = "session-key",
                                      .user = "listener"};

} // namespace

int main(const int argc, char** argv) {
    require(argc == 2, "usage: engine_lastfm_test <fixture-dir>");
    const std::filesystem::path fixtures{argv[1]};
    const auto directory = std::filesystem::temp_directory_path() /
                           ("trackknife-lastfm-" + core::StableId::random().to_string());
    std::filesystem::create_directories(directory);
    const auto state_file = directory / "lastfm.json";
    engine::LocalCatalogue catalogue{directory / "library.sqlite"};
    require(catalogue.prepare().has_value(), "the catalogue opens");
    auto player = engine::Player::create_without_audio();
    RecordingAudition audition;
    require(player->set_output(&audition).has_value(), "the player plays on the test's output");
    FakeLastFm fake;

    // A file outside the library: named by what the client queued it with.
    engine::QueueEntry song;
    song.source.raw_path = "/music/elsewhere/song.flac";
    song.duration_ms = 200'000;
    song.title = "Song";
    song.group.artist = "Artist";
    song.group.album = "Album";
    player->replace_queue({song});
    require(player->play_entry(song.entry_id).has_value(), "the song plays");

    {
        engine::LastFm lastfm{*player, catalogue, state_file, fake.endpoint()};
        require(!lastfm.status().enabled, "nothing is sent before a session is handed over");
        require(lastfm.set_session(session).has_value(), "a session is handed over");
        struct stat status{};
        require(::stat(state_file.c_str(), &status) == 0 && (status.st_mode & 0777) == 0600,
                "and kept where only its owner can read it");

        // Last.fm is down when the listen completes: it waits in the outbox.
        fake.refuse_scrobbles(true);
        const std::int64_t wall = 1'800'000'000;
        for (std::int64_t second = 0; second <= 130; ++second) {
            audition.advance_to(second * 1'000);
            lastfm.tick(second * 1'000, wall + second);
        }
        auto requests = fake.requests();
        require(count_of(requests, "track.updateNowPlaying") == 1U, "now playing is said once");
        require(count_of(requests, "track.scrobble") >= 1U, "the listen is offered");
        require(lastfm.status().pending == 1U, "and kept while Last.fm refuses it");

        // The on-disk listen and its original start time survive reopening.
        const auto snapshot = directory / "offline.json";
        std::filesystem::copy_file(state_file, snapshot);
        // Reply after another account has taken over, without relying on
        // a sleep or the worker's timing.
        const auto swap_file = directory / "swap.json";
        std::filesystem::copy_file(snapshot, swap_file);
        FakeLastFm delayed;
        engine::LastFm swapping{*player, catalogue, swap_file, delayed.endpoint()};
        delayed.next_scrobble([&swapping] {
            auto other = session;
            other.user = "another";
            other.session_key = "fresh-session";
            require(swapping.set_session(other).has_value(), "another account takes over");
            return R"({"error":9})";
        });
        swapping.tick(0, wall);
        swapping.tick(1'000, wall + 1);
        require(swapping.status().user == "another" && swapping.status().pending == 0 &&
                    swapping.status().message == "Connected",
                "an old rejection cannot expire the new account");
        swapping.tick(2'000, wall + 2);
        require(delayed.requests().back().at("sk") == "fresh-session",
                "the new account still sends");

        // A bad acknowledgement keeps the listen, even across a restart.
        const auto invalid_file = directory / "invalid.json";
        std::filesystem::copy_file(snapshot, invalid_file);
        engine::LastFm checking{*player, catalogue, invalid_file, delayed.endpoint()};
        delayed.next_scrobble(
            [] { return R"({"scrobbles":{"@attr":{"accepted":"1oops","ignored":"0"}}})"; });
        checking.tick(0, wall);
        checking.tick(1'000, wall + 1);
        require(checking.status().pending == 1 &&
                    checking.status().message == "Invalid scrobble acknowledgement",
                "a malformed count cannot acknowledge the listen");
        engine::LastFm retry{*player, catalogue, invalid_file, delayed.endpoint()};
        require(retry.status().pending == 1, "the ambiguous reply preserved the saved queue");
        delayed.next_scrobble([&retry] {
            require(retry.set_session(session).has_value(),
                    "the same account is handed over again");
            return R"({"scrobbles":{"@attr":{"accepted":"1","ignored":"0"}}})";
        });
        retry.tick(0, wall);
        retry.tick(1'000, wall + 1);
        require(retry.status().pending == 0,
                "an accepted listen is not sent twice after a credential refresh");

        // Force a save failure without depending on the test process's permissions.
        const auto moved = directory / "retained.json";
        std::filesystem::rename(invalid_file, moved);
        std::filesystem::create_directory(invalid_file);
        require(!checking.clear() && checking.status().pending == 1 && checking.status().enabled,
                "a failed sign-out leaves both the account and queued listen intact");
        require(!checking.set_library_only(true) && !checking.status().library_only,
                "an option that could not be saved is not applied");

        const auto broken = directory / "broken.json";
        const std::string original =
            R"({"version":1,"session":"x","enabled":true,"pending":[{"title":42}]})";
        std::ofstream{broken} << original;
        engine::LastFm blocked{*player, catalogue, broken, delayed.endpoint()};
        require(!blocked.status().enabled && !blocked.set_session(session) && !blocked.clear(),
                "invalid saved types block submission and replacement");
        std::string retained;
        std::getline(std::ifstream{broken}, retained);
        require(retained == original, "the unreadable file survives unchanged");

        FakeLastFm restarted_server;
        engine::LastFm restored{*player, catalogue, snapshot, restarted_server.endpoint()};
        require(restored.status().pending == 1U, "a queued scrobble survives restart");
        restored.tick(0, wall + 131);
        restored.tick(1'000, wall + 132);
        const auto retried = restarted_server.requests();
        require(restored.status().pending == 0U && !retried.empty() &&
                    retried.back().at("timestamp") == std::to_string(wall),
                "a restored scrobble is dated when the track started");

        // Back: sent, once, as what was playing and when it started.
        fake.refuse_scrobbles(false);
        for (std::int64_t second = 131; second <= 400 && lastfm.status().pending > 0U; ++second) {
            audition.advance_to(std::min<std::int64_t>(second, 199) * 1'000);
            lastfm.tick(second * 1'000, wall + second);
        }
        require(lastfm.status().pending == 0U, "the listen is sent once Last.fm is back");
        requests = fake.requests();
        const auto& scrobble = requests.back();
        require(scrobble.at("method") == "track.scrobble", "as a scrobble");
        require(scrobble.at("artist") == "Artist" && scrobble.at("track") == "Song" &&
                    scrobble.at("album") == "Album",
                "of the song, by what it was queued as");
        require(scrobble.at("timestamp") == std::to_string(wall), "dated when it started");
        require(scrobble.at("sk") == "session-key" && scrobble.at("api_sig").size() == 32U,
                "signed with the session");
        lastfm.stop();
    }

    // The session outlives the engine, and love reaches Last.fm for any
    // client that asks, for the track playing.
    engine::LastFm again{*player, catalogue, state_file, fake.endpoint()};
    require(again.status().user == "listener" && again.status().enabled,
            "a restarted engine keeps its session");
    require(again.love(std::nullopt, std::nullopt, true).has_value(), "the playing track is loved");
    const auto requests = fake.requests();
    require(requests.back().at("method") == "track.love" && requests.back().at("track") == "Song",
            "as itself");
    require(again.clear().has_value() && !again.status().enabled, "and signing out stops it");
    again.stop();

    // Only the library's tracks, when that is asked for: a file from
    // elsewhere is neither playing nor a listen, one the library indexes is
    // both.
    {
        const auto music = directory / "music";
        materialize(fixtures, "rich-metadata-flac.b64", music / "Album" / "01.flac");
        require(catalogue.add_root(music.string()).has_value(), "a music folder is added");
        trackknife::persistence::LibraryScanProgress progress;
        require(catalogue.scan({}, progress).has_value(), "and scanned");
        const auto only_file = directory / "only.json";
        engine::LastFm only{*player, catalogue, only_file, fake.endpoint()};
        require(only.set_session(session, true).has_value() && only.status().library_only,
                "a session is handed over to scrobble the library only");

        const auto listen = [&](const std::int64_t from) {
            for (std::int64_t second = 0; second <= 130; ++second) {
                audition.advance_to(second * 1'000);
                only.tick((from + second) * 1'000, 1'900'000'000 + from + second);
            }
        };
        player->replace_queue({song});
        require(player->play_entry(song.entry_id).has_value(), "the song from elsewhere plays");
        const auto before = fake.requests().size();
        listen(0);
        require(fake.requests().size() == before && only.status().pending == 0U,
                "a file outside the library is not scrobbled, nor said to be playing");

        engine::QueueEntry kept;
        kept.source.raw_path = (music / "Album" / "01.flac").string();
        kept.duration_ms = 200'000;
        kept.title = "Queued as";
        kept.group.artist = "Someone";
        player->replace_queue({kept});
        require(player->play_entry(kept.entry_id).has_value(), "the library's track plays");
        listen(1'000);
        const auto after = fake.requests();
        require(after.size() == before + 2U &&
                    after[before].at("method") == "track.updateNowPlaying",
                "the library's track is said to be playing");
        require(after.back().at("method") == "track.scrobble" &&
                    after.back().at("track") == "Metadata Fixture",
                "and scrobbled, by the library's tags");

        engine::LastFm reread{*player, catalogue, only_file, fake.endpoint()};
        require(reread.status().library_only, "the choice outlives a restart");
        require(only.set_library_only(false).has_value() && !only.status().library_only,
                "and can be taken back");
    }

    // What Last.fm suggests, for a dynamic playlist -- read with
    // the account's API key.
    {
        const auto suggestions_file = directory / "suggestions.json";
        engine::LastFm lastfm{*player, catalogue, suggestions_file, fake.endpoint()};
        const auto without = lastfm.suggestions("track.getSimilar", {{"artist", "A"}}, 10U);
        require(!without && without.error().message.find("Sign in") != std::string::npos,
                "without an account there is no key to ask with");
        require(lastfm.set_session(session).has_value(), "an account");
        const auto similar = lastfm.suggestions("track.getSimilar",
                                                {{"artist", "Seed & Co"}, {"track", "Song"}}, 10U);
        require(similar.has_value(), "similar tracks");
        require(*similar ==
                    std::vector<engine::LastFmSuggestion>{{"A & B", "First"}, {"C", "Second"}},
                "in Last.fm's order, those without a title left out");
        const auto asked = fake.requests().back();
        require(asked.at("http") == "GET" && asked.at("api_key") == session.api_key &&
                    asked.at("artist") == "Seed & Co" && asked.at("limit") == "10" &&
                    !asked.contains("sk") && !asked.contains("api_sig"),
                "a read, with the key and nothing secret");
        require(lastfm.suggestions("track.getSimilar", {{"artist", "A"}}, 1U)->size() == 1U,
                "at most as many as asked");
        const auto loved = lastfm.suggestions("user.getLovedTracks", {{"user", "u"}}, 10U);
        require(loved && loved->size() == 1U && loved->front().title == "Only",
                "one track, answered alone");
        const auto refused = lastfm.suggestions("track.getSimilar", {{"artist", "Nobody"}}, 10U);
        require(!refused && refused.error().message == "Last.fm: Track not found",
                "Last.fm's refusal is said");
        engine::LastFm unreachable{*player, catalogue, suggestions_file, "http://127.0.0.1:1/2.0/"};
        const auto down = unreachable.suggestions("track.getSimilar", {{"artist", "A"}}, 10U);
        require(!down && down.error().message.find("api_key") == std::string::npos &&
                    down.error().message.find(session.api_key) == std::string::npos,
                "an unreachable Last.fm is said without the key");
    }

    std::filesystem::remove_all(directory);
    std::cout << "engine lastfm: 3 scenarios\n";
    return EXIT_SUCCESS;
}
