// SPDX-License-Identifier: GPL-3.0-only

// An engine playing on an output agent, both real and in one
// process -- the engine's player, its outputs and a socket on one side; the
// agent with this machine's audio on the other, streaming what it plays from
// the engine.

#include "agent/agent.hpp"
#include "agent/speaker_arbiter.hpp"
#include "test_checks.hpp"
#include "trackknife/engine/list_methods.hpp"
#include "trackknife/engine/media_streams.hpp"
#include "trackknife/engine/outputs.hpp"
#include "trackknife/engine/playback_methods.hpp"
#include "trackknife/engine/player.hpp"
#include "trackknife/engine/server.hpp"
#include "trackknife/engine/stream_server.hpp"
#include "trackknife/engine/workspace.hpp"
#include "trackknife/protocol/message.hpp"

#include <taglib/flacfile.h>
#include <taglib/tpropertymap.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <string>
#include <thread>
#include <utility>

namespace {

namespace engine = trackknife::engine;
namespace core = trackknife::core;
namespace audio = trackknife::audio;
namespace protocol = trackknife::protocol;
namespace output = trackknife::output;

using checks::require;

[[nodiscard]] bool eventually(const std::function<bool()>& condition,
                              const std::chrono::seconds patience = std::chrono::seconds{10}) {
    const auto deadline = std::chrono::steady_clock::now() + patience;
    while (std::chrono::steady_clock::now() < deadline) {
        if (condition()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{25});
    }
    return condition();
}

// Silence long enough to pause, move and seek in; the fixtures run for a
// second at most.
[[nodiscard]] bool write_silence(const std::filesystem::path& destination, const int seconds) {
    constexpr std::uint32_t rate = 44'100;
    const std::uint32_t data_bytes = rate * 2U * 2U * static_cast<std::uint32_t>(seconds);
    std::ofstream output{destination, std::ios::binary};
    const auto u32 = [&output](const std::uint32_t value) {
        output.put(static_cast<char>(value & 0xFFU));
        output.put(static_cast<char>((value >> 8U) & 0xFFU));
        output.put(static_cast<char>((value >> 16U) & 0xFFU));
        output.put(static_cast<char>((value >> 24U) & 0xFFU));
    };
    const auto u16 = [&output](const std::uint16_t value) {
        output.put(static_cast<char>(value & 0xFFU));
        output.put(static_cast<char>((value >> 8U) & 0xFFU));
    };
    output.write("RIFF", 4);
    u32(36U + data_bytes);
    output.write("WAVEfmt ", 8);
    u32(16U);
    u16(1U);
    u16(2U);
    u32(rate);
    u32(rate * 4U);
    u16(4U);
    u16(16U);
    output.write("data", 4);
    u32(data_bytes);
    const std::string zeros(data_bytes, '\0');
    output.write(zeros.data(), static_cast<std::streamsize>(zeros.size()));
    return output.good();
}

[[nodiscard]] engine::QueueEntry entry(const std::filesystem::path& path) {
    engine::QueueEntry made;
    made.source.raw_path = path.string();
    // Gain as a client sends it with the queue, so what an agent applies can
    // be measured.
    made.replay_gain = trackknife::formats::ReplayGainInfo{
        .track_gain_db = -6.0, .track_peak = 0.5, .album_gain_db = -8.0, .album_peak = 0.5};
    return made;
}

// One HTTP exchange with the stream server, as raw as a decoder's: the
// response's head and body together.
[[nodiscard]] std::string fetch(const std::uint16_t port, const std::string& request) {
    const auto descriptor = ::socket(AF_INET, SOCK_STREAM, 0);
    if (descriptor < 0) {
        return {};
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    if (::connect(descriptor, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        ::close(descriptor);
        return {};
    }
    static_cast<void>(::send(descriptor, request.data(), request.size(), MSG_NOSIGNAL));
    std::string response;
    std::array<char, 4096> buffer{};
    while (true) {
        const auto received = ::recv(descriptor, buffer.data(), buffer.size(), 0);
        if (received <= 0) {
            break;
        }
        response.append(buffer.data(), static_cast<std::size_t>(received));
    }
    ::close(descriptor);
    return response;
}

[[nodiscard]] std::string percent_encoded(const std::string& text) {
    std::string encoded;
    for (const auto character : text) {
        if (std::isalnum(static_cast<unsigned char>(character)) != 0) {
            encoded.push_back(character);
        } else {
            static constexpr char digits[] = "0123456789ABCDEF";
            const auto byte = static_cast<unsigned char>(character);
            encoded.push_back('%');
            encoded.push_back(digits[byte >> 4U]);
            encoded.push_back(digits[byte & 0x0FU]);
        }
    }
    return encoded;
}

[[nodiscard]] std::string stream_request(const std::filesystem::path& path,
                                         const std::string& token, const std::string& range = {}) {
    return "GET /stream?path=" + percent_encoded(protocol::encode_raw_path(path.string())) +
           "&token=" + percent_encoded(token) + " HTTP/1.1\r\nHost: engine\r\n" +
           (range.empty() ? std::string{} : "Range: " + range + "\r\n") + "\r\n";
}

// A fixture, decoded from its base64 text.
[[nodiscard]] bool write_fixture(const std::string& name,
                                 const std::filesystem::path& destination) {
    std::ifstream input{std::filesystem::path{MELODY_AUDIO_FIXTURE_DIR} / name};
    const std::string encoded{std::istreambuf_iterator<char>{input}, {}};
    static constexpr std::string_view alphabet{
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"};
    std::string decoded;
    std::uint32_t buffer = 0U;
    int bits = 0;
    for (const auto character : encoded) {
        const auto value = alphabet.find(character);
        if (value == std::string_view::npos) {
            continue;
        }
        buffer = (buffer << 6U) | static_cast<std::uint32_t>(value);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            decoded.push_back(static_cast<char>((buffer >> static_cast<unsigned>(bits)) & 0xFFU));
        }
    }
    std::ofstream output{destination, std::ios::binary};
    output.write(decoded.data(), static_cast<std::streamsize>(decoded.size()));
    return !decoded.empty() && output.good();
}

// Over TCP with the engine's token, as an agent on another machine connects.
[[nodiscard]] std::unique_ptr<trackknife::agent::Agent>
start_agent(const std::uint16_t port, const std::string& token = "agent-test-token",
            const std::string& name = "bedside", trackknife::agent::StreamChoice stream = {},
            const double offline_speed = 0.0) {
    // Above zero, the agent plays on no device, that many times as fast as
    // real time.
    std::unique_ptr<audio::LocalAuditionService> audition;
    if (offline_speed > 0.0) {
        audio::LocalAuditionConfig config;
        config.output.offline_speed = offline_speed;
        auto created = audio::LocalAuditionService::create(config);
        if (!created) {
            return nullptr;
        }
        audition = std::move(*created);
    }
    auto agent = trackknife::agent::Agent::create(
        trackknife::agent::AgentConfig{
            .server =
                protocol::Endpoint{.socket = {}, .host = "127.0.0.1", .port = port, .token = token},
            .name = name,
            .stream = stream},
        std::move(audition));
    if (!agent) {
        return nullptr;
    }
    (*agent)->start();
    return std::move(*agent);
}

void independent(const std::filesystem::path& music, engine::Workspace& workspace) {
    using protocol::Json;
    const auto first = entry(music / "one.wav");
    const auto second = entry(music / "long.wav");
    const auto waiting = entry(music / "two.wav");
    const auto bind = [](protocol::Dispatcher& d, engine::Player& player, const std::string&) {
        engine::register_playback_methods(d, player);
    };
    std::string other;
    {
        auto primary = engine::Player::create_without_audio();
        protocol::Dispatcher methods;
        auto server = engine::Server::listen_tcp("127.0.0.1", 0, methods, "two-agents");
        require(server.has_value(), "two agents have a server");
        engine::MediaStreams media{nullptr};
        auto streams = engine::StreamServer::listen(
            "127.0.0.1", 0, [&](std::string_view query) { return media.resolve(query); });
        require(streams.has_value(), "two streams can be served");
        engine::Outputs outputs{*primary,
                                output::AgentPaths{.stream_port = (*streams)->port(),
                                                   .stream_host = {},
                                                   .stream_token = {}},
                                &workspace, (*server)->sink()};
        outputs.enable_playbacks(
            methods,
            [&](protocol::Dispatcher& d, engine::Player& player, const std::string& id) {
                bind(d, player, id);
                engine::register_list_methods(d, workspace, {}, player, nullptr, &outputs);
            },
            {}, &media);
        engine::register_output_methods(methods, outputs);
        outputs.restore();
        (*server)->on_agent([&outputs](const Json& params, int fd) { outputs.admit(params, fd); });
        (*streams)->start();
        (*server)->start();
        const auto call = [&](const std::string& method, const Json& params) {
            return methods.dispatch(protocol::Request{.id = 1, .method = method, .params = params});
        };
        auto office = start_agent((*server)->port(), "two-agents", "Office", {}, 1.0);
        require(office && eventually([&] {
                    return office->registered() && !outputs.list().empty() &&
                           outputs.list().front().selected;
                }),
                "the first speaker is the default");
        auto kitchen = start_agent((*server)->port(), "two-agents", "Kitchen", {}, 1.0);
        require(kitchen &&
                    eventually([&] { return kitchen->registered() && outputs.list().size() == 2; }),
                "both speakers appear once");
        primary->replace_queue({first});
        require(primary->play_entry(first.entry_id).has_value(), "first playback starts");
        const auto target = Json{{"id", "agent:Kitchen"}};
        const auto control = call("outputs.control", target);
        require(control.result.has_value(), "control idle kitchen");
        other = control.result->at("playback").get<std::string>();
        require(other != "main" && call("outputs.control", target).result == control.result,
                "another controller follows the same queue");
        const auto routed = Json{{"playback", other}};
        require(call("playback.state", routed).result->at("queue_size") == 0,
                "kitchen starts empty");
        require(call("playback.replace_queue",
                     Json{{"playback", other}, {"entries", engine::queue_json({second})}})
                    .result.has_value(),
                "second queue accepted");
        require(
            call("playback.play", Json{{"playback", other}, {"entry", second.entry_id.to_string()}})
                .result.has_value(),
            "second playback starts");
        require(eventually([&] {
                    return primary->state().status == "playing" &&
                           call("playback.state", routed).result->at("status") == "playing";
                }),
                "both agents play simultaneously");
        const auto kitchen_url = kitchen->audition().snapshot().raw_path;
        const auto office_url = office->audition().snapshot().raw_path;
        const auto kitchen_token =
            output::query_value(kitchen_url.substr(kitchen_url.find('?') + 1), "token");
        require(kitchen_token && office_url.find(*kitchen_token) == std::string::npos,
                "speakers get different tokens");
        require(fetch((*streams)->port(), stream_request(music / "one.wav", *kitchen_token))
                    .starts_with("HTTP/1.1 404"),
                "the other speaker's file is out of scope");
        require(call("outputs.select", target).error.has_value(),
                "an occupied output requires review");
        const auto reviewed = [&] {
            auto move = target;
            for (const auto& item : outputs.list())
                move[item.selected ? "source" : "destination"] = item.stamp;
            return move;
        };
        require(call("playback.replace_queue", Json{{"playback", other},
                                                    {"require_empty", true},
                                                    {"entries", engine::queue_json({first})}})
                    .error.has_value(),
                "the second controller cannot overwrite a just-started queue");
        auto* kitchen_player = outputs.player(other);
        const auto created =
            call("list.save", Json{{"name", "Together"},
                                   {"kind", "working"},
                                   {"items", engine::queue_json({first, second})}});
        require(created.result.has_value(), "working playlist created");
        const auto shared = created.result->at("id").get<std::string>();
        require(call("list.play", Json{{"id", shared}}).result.has_value() &&
                    call("list.play", Json{{"id", shared},
                                           {"playback", other},
                                           {"entry", second.entry_id.to_string()}})
                        .result.has_value(),
                "both speakers can play one playlist at different entries");
        const auto move = Json{{"move", Json::array({second.entry_id.to_string()})}};
        require(call("list.edit",
                     Json{{"id", shared}, {"revision", 1U}, {"edits", Json::array({move})}})
                    .result.has_value(),
                "shared playlist reordered");
        require(primary->queue().front().entry_id == second.entry_id &&
                    kitchen_player->queue().front().entry_id == second.entry_id &&
                    primary->state().entry == first.entry_id &&
                    kitchen_player->state().entry == second.entry_id,
                "the order follows the playlist and the playheads stay independent");
        // Return to disjoint queues for the access check after moving speakers.
        primary->replace_queue({first});
        kitchen_player->replace_queue({second});
        kitchen_player->enqueue({waiting});
        require(kitchen_player->request(waiting.entry_id).has_value() &&
                    primary->request_entries().empty(),
                "Up Next belongs to the controlled queue");
        const auto stale = reviewed();
        require(call("playback.pause", routed).result.has_value(), "pause the second queue");
        require(eventually([&] {
                    return call("playback.state", routed).result->at("status") == "paused";
                }) &&
                    primary->state().status == "playing",
                "the first keeps playing");
        require(call("outputs.select", stale).error.has_value(),
                "a changed destination needs a new review");
        const auto original_instance = primary->state().instance;
        require(call("outputs.select", reviewed()).result.has_value(),
                "a reviewed exchange succeeds");
        require(eventually([&] {
                    return primary->state().status == "playing" &&
                           call("playback.state", routed).result->at("status") == "paused" &&
                           kitchen->audition().snapshot().raw_path.find(
                               percent_encoded(protocol::encode_raw_path(first.source.raw_path))) !=
                               std::string::npos;
                }),
                "music moves and the displaced queue waits");
        require(primary->state().instance == original_instance,
                "switching devices continues one listen");
        require(fetch((*streams)->port(), stream_request(music / "long.wav", *kitchen_token))
                    .starts_with("HTTP/1.1 404"),
                "a moved agent loses access to the displaced queue");
        require(call("playback.state", Json{{"playback", "missing"}}).error.has_value(),
                "stale targets cannot act on the original queue");
        require(call("playback.state", Json{{"playback", 1}}).error.has_value() &&
                    call("outputs.control", Json{{"id", false}}).error.has_value(),
                "invalid ids never fall back to the original queue");
        outputs.stop();
        office->stop();
        kitchen->stop();
        (*server)->stop();
        (*streams)->stop();
    }
    {
        auto primary = engine::Player::create_without_audio();
        protocol::Dispatcher methods;
        engine::Outputs outputs{*primary, {}, &workspace, {}};
        outputs.enable_playbacks(methods, bind);
        outputs.restore();
        require(outputs.players().size() == 2 && primary->queue().size() == 1 &&
                    primary->queue().front().entry_id == first.entry_id,
                "original queue restored");
        auto* restored = outputs.players().back();
        require(restored->queue().size() == 1 &&
                    restored->queue().front().entry_id == second.entry_id,
                "other queue restored");
        require(outputs.control("agent:Office")->at("playback") == other &&
                    outputs.control("agent:Kitchen")->at("playback") == "main",
                "both assignments restored together");
        const auto requests = restored->request_entries();
        require(requests.size() == 1 && requests.front().entry_id == waiting.entry_id &&
                    primary->request_entries().empty(),
                "Up Next follows the displaced queue through restart");
        require(primary->state().status != "playing" && restored->state().status != "playing",
                "restart is silent");
    }
}

} // namespace

int main(int argc, char** argv) {
    require(argc >= 1, "no arguments are needed");
    static_cast<void>(argv);
    const auto directory = std::filesystem::temp_directory_path() /
                           ("trackknife-output-agent-" + core::StableId::random().to_string());
    const auto engine_root = directory / "engine-music";
    std::filesystem::create_directories(engine_root);
    // A listen needs a track over 30 seconds, half of it heard.
    require(write_silence(engine_root / "one.wav", 30) &&
                write_silence(engine_root / "two.wav", 2) &&
                write_silence(engine_root / "long.wav", 32),
            "the test audio must be written");
    // Whether an agent's stream is of this file of the engine's.
    const auto streams_file = [&engine_root](const std::string& url, const char* name) {
        return url.find(percent_encoded(
                   protocol::encode_raw_path((engine_root / name).string()))) != std::string::npos;
    };

    {
        auto other = engine::Workspace::open(directory / "independent.sqlite");
        require(other.has_value(), "independent workspace opens");
        independent(engine_root, *other);
    }
    auto workspace = engine::Workspace::open(directory / "lists.sqlite");
    require(workspace.has_value(), "the workspace must open");
    auto player = engine::Player::create_without_audio();
    protocol::Dispatcher dispatcher;
    engine::register_playback_methods(dispatcher, *player);
    auto server = engine::Server::listen_tcp("127.0.0.1", 0, dispatcher, "agent-test-token");
    require(server.has_value(), "the engine must listen");
    const auto port = (*server)->port();
    // Streams for an agent with no copy: whatever the player holds, nothing
    // else.
    const std::string stream_token{"stream-test-token"};
    engine::MediaStreams media{nullptr};
    media.grant(stream_token,
                [&player](const std::string& raw_path) { return player->holds(raw_path); });
    auto streams = engine::StreamServer::listen(
        "127.0.0.1", 0, [&media](const std::string_view query) { return media.resolve(query); });
    require(streams.has_value(), "the engine must serve streams");
    (*streams)->start();
    const auto stream_port = (*streams)->port();
    engine::Outputs outputs{*player,
                            trackknife::output::AgentPaths{.stream_port = stream_port,
                                                           .stream_host = {},
                                                           .stream_token = stream_token},
                            &*workspace, (*server)->sink()};
    engine::register_output_methods(dispatcher, outputs);
    (*server)->on_agent([&outputs](const protocol::Json& params, const int descriptor) {
        outputs.admit(params, descriptor);
    });
    (*server)->start();

    // Offline, eight times as fast: a listen needs half a 32-second track
    // heard, which in real time took this test 16 seconds. The agent that
    // comes back later plays in real time, for what turns on real timing.
    constexpr double listening_speed = 8.0;
    auto agent = start_agent(port, "agent-test-token", "bedside", {}, listening_speed);
    if (!agent) {
        std::cerr << "output agent: no audio output here; skipping\n";
        (*server)->stop();
        std::filesystem::remove_all(directory);
        return EXIT_SUCCESS;
    }
    // A wrong token is refused: by the time the right one is listed, the
    // wrong one, started alongside, is nowhere.
    auto impostor = start_agent(port, "not-the-token", "impostor");
    require(impostor != nullptr, "a second agent starts");
    require(eventually([&] { return agent->registered(); }), "the agent registers");
    require(eventually([&] {
                const auto listed = outputs.list();
                return listed.size() == 1U && listed.front().id == "agent:bedside" &&
                       listed.front().online;
            }),
            "and is listed, online");
    require(!impostor->registered(), "an agent with the wrong token is refused");
    impostor->stop();
    impostor.reset();
    // An engine with no audio of its own plays on the first agent there is.
    require(eventually([&] { return outputs.list().front().selected; }),
            "the first agent is taken up when there is nothing else to play on");

    // Played on the agent, streamed from the engine.
    require(outputs.select("agent:bedside").has_value(), "the agent can be chosen");
    // A track heard on an agent is a listen, as on the engine's own output:
    // the engine knows the revision of the file it gave, which listening is
    // credited to -- without it, nothing played on an agent ever counted.
    {
        const std::vector<engine::QueueEntry> heard{entry(engine_root / "long.wav")};
        player->replace_queue(heard);
        require(player->play_entry(heard[0].entry_id).has_value(), "a track plays");
        const auto started = std::chrono::steady_clock::now();
        // The test's clock runs as fast as the agent plays: a listen is
        // credited no faster than the clock the engine is given moves.
        require(
            eventually(
                [&] {
                    const auto now = static_cast<std::int64_t>(
                        listening_speed *
                        static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                std::chrono::steady_clock::now() - started)
                                                .count()));
                    return player->observe(now).listened_entry == heard[0].entry_id;
                },
                std::chrono::seconds{30}),
            "and, half of it heard, is a listen");
        require(player->stop().has_value(), "and stops");
    }
    const std::vector<engine::QueueEntry> entries{entry(engine_root / "one.wav"),
                                                  entry(engine_root / "two.wav")};
    player->replace_queue(entries);
    require(player->play_entry(entries[0].entry_id).has_value(), "playing on the agent starts");
    require(
        eventually([&] { return streams_file(agent->audition().snapshot().raw_path, "one.wav"); }),
        "the agent streams the file");
    require(eventually([&] { return player->state().status == "playing"; }),
            "and the engine reports it playing");
    require(player->state().entry == entries[0].entry_id, "the entry it names");

    require(player->pause().has_value(), "pausing reaches the agent");
    require(eventually([&] {
                return agent->audition().snapshot().state == audio::LocalAuditionState::paused;
            }),
            "the agent pauses");
    // Reported back: the engine knows it is paused, which is what the agent
    // coming back must honour.
    require(eventually([&] { return player->state().status == "paused"; }),
            "and the engine hears that it did");
    const auto paused_at = player->state().position_ms;

    // What the engine was asked holds for whichever agent plays: gain set now
    // must reach an agent that starts afresh, which begins with it off.
    require(player->set_replay_gain_mode(audio::ReplayGainMode::album).has_value(),
            "album gain is set");
    require(player
                ->set_replay_gain_preamps(
                    audio::ReplayGainPreamps{.with_gain_db = 3.0F, .without_gain_db = -2.0F})
                .has_value(),
            "and a preamp");
    // Album gain -8 dB with a +3 dB preamp: the track plays at -5 dB.
    const auto expected = static_cast<float>(std::pow(10.0, -5.0 / 20.0));
    const auto applies = [&expected](trackknife::agent::Agent& playing) {
        const auto snapshot = playing.audition().snapshot();
        return snapshot.replay_gain_mode == audio::ReplayGainMode::album &&
               std::abs(snapshot.effective_replay_gain_multiplier - expected) < 0.01F;
    };
    require(eventually([&] { return applies(*agent); }), "the agent plays at album gain");

    // The agent goes away -- a reboot -- and comes back under its name. The
    // music is still there, where it was, still paused.
    agent->stop();
    agent.reset();
    require(eventually([&] { return !outputs.list().front().online; }),
            "a gone agent is listed offline");
    require(player->state().status != "playing", "and nothing is taken for playing");
    auto returned = start_agent(port);
    require(returned != nullptr && eventually([&] { return returned->registered(); }),
            "the agent comes back");
    require(eventually([&] {
                const auto snapshot = returned->audition().snapshot();
                return streams_file(snapshot.raw_path, "one.wav") &&
                       snapshot.state == audio::LocalAuditionState::paused;
            }),
            "and takes up the same track, paused");
    require(eventually([&] { return player->state().position_ms >= paused_at - 50; }),
            "at the same place");
    require(eventually([&] {
                const auto snapshot = returned->audition().snapshot();
                return snapshot.replay_gain_mode == audio::ReplayGainMode::album &&
                       snapshot.replay_gain_preamps.with_gain_db == 3.0F &&
                       snapshot.replay_gain_preamps.without_gain_db == -2.0F;
            }),
            "with the gain it was set to, not a new agent's off");
    require(eventually([&] { return applies(*returned); }),
            "and the track it takes up plays at that gain, not louder");

    // The engine's player decides what comes next, and the agent plays it.
    require(player->seek_ms(29'000).has_value(), "seeking reaches the agent");
    require(player->resume().has_value(), "resuming plays on the agent");
    require(eventually(
                [&] {
                    static_cast<void>(player->advance_if_ended());
                    return player->state().entry == entries[1].entry_id;
                },
                std::chrono::seconds{20}),
            "the player moves to the next entry when the agent finishes one");
    require(eventually(
                [&] { return streams_file(returned->audition().snapshot().raw_path, "two.wav"); }),
            "which the agent plays");

    // An agent that drops after a gapless handover, with the next track
    // armed, and comes back: a new agent process counts its handovers from
    // nothing, which once read to the engine as one more handover, so the
    // track after the one playing was taken up, at the place reached in
    // the one playing.
    {
        const std::vector<engine::QueueEntry> chained{entry(engine_root / "two.wav"),
                                                      entry(engine_root / "one.wav"),
                                                      entry(engine_root / "two.wav")};
        player->replace_queue(chained);
        require(player->play_entry(chained[0].entry_id).has_value(), "a short track plays");
        require(eventually(
                    [&] {
                        static_cast<void>(player->advance_if_ended());
                        const auto state = player->state();
                        return state.entry == chained[1].entry_id &&
                               state.gapless_entry == chained[2].entry_id;
                    },
                    std::chrono::seconds{20}),
                "the next one follows it, and the one after is armed");
        require(player->pause().has_value(), "and is paused");
        require(eventually([&] { return player->state().status == "paused"; }),
                "the engine hears it paused");
        returned->stop();
        returned.reset();
        require(eventually([&] { return !outputs.list().front().online; }), "the agent goes away");
        // The engine's watcher samples the player all along, the agent's
        // return included.
        std::atomic<bool> watching{true};
        std::thread watcher{[&] {
            while (watching.load()) {
                static_cast<void>(player->advance_if_ended());
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
            }
        }};
        returned = start_agent(port);
        const bool back = returned != nullptr && eventually([&] { return returned->registered(); });
        const bool taken_up = back && eventually([&] {
                                  const auto snapshot = returned->audition().snapshot();
                                  return snapshot.state == audio::LocalAuditionState::paused &&
                                         !snapshot.raw_path.empty();
                              });
        std::this_thread::sleep_for(std::chrono::milliseconds{200});
        watching.store(false);
        watcher.join();
        require(back, "and comes back");
        require(taken_up, "taking the music up, paused");
        require(streams_file(returned->audition().snapshot().raw_path, "one.wav"),
                "the track that was playing, not the one after");
        require(player->state().entry == chained[1].entry_id,
                "the engine still names that track, not the one after");
        static_cast<void>(player->stop());
    }

    static_cast<void>(player->stop());
    player->replace_queue(entries);
    returned->stop();

    // The stream server hands out what the player holds, and only that.
    const auto held = engine_root / "one.wav";
    const auto whole = fetch(stream_port, stream_request(held, stream_token));
    require(whole.starts_with("HTTP/1.1 200 OK\r\n") &&
                whole.find("Accept-Ranges: bytes") != std::string::npos &&
                whole.ends_with(std::string(64, '\0')),
            "a held file is served whole");
    const auto part = fetch(stream_port, stream_request(held, stream_token, "bytes=0-3"));
    require(part.starts_with("HTTP/1.1 206 Partial Content\r\n") &&
                part.find("Content-Range: bytes 0-3/") != std::string::npos &&
                part.ends_with("\r\n\r\nRIFF"),
            "and in part, for a decoder that seeks");
    require(fetch(stream_port, stream_request(held, "a guess"))
                .starts_with("HTTP/1.1 403 Forbidden\r\n"),
            "a wrong token is refused");
    const auto elsewhere = directory / "lists.sqlite";
    require(fetch(stream_port, stream_request(elsewhere, stream_token))
                .starts_with("HTTP/1.1 404 Not Found\r\n"),
            "a file the player does not hold is not there, token or not");
    require(fetch(stream_port, stream_request(held, stream_token, "bytes=999999999-"))
                .starts_with("HTTP/1.1 416 "),
            "a range past the end is refused");

    // Another agent streams too, seeks in the stream and moves on to the
    // next entry.
    auto kitchen = start_agent(port, "agent-test-token", "kitchen");
    require(kitchen != nullptr && eventually([&] { return kitchen->registered(); }),
            "a streaming agent registers");
    require(eventually([&] {
                for (const auto& listed : outputs.list()) {
                    if (listed.id == "agent:kitchen") {
                        return listed.online;
                    }
                }
                return false;
            }),
            "and is listed");
    require(outputs.select("agent:kitchen").has_value(), "the streaming agent can be chosen");
    player->replace_queue(entries);
    require(player->play_entry(entries[0].entry_id).has_value(), "playing on it starts");
    const auto stream_prefix = "http://127.0.0.1:" + std::to_string(stream_port) + "/stream?";
    require(eventually([&] {
                const auto snapshot = kitchen->audition().snapshot();
                return snapshot.raw_path.starts_with(stream_prefix) &&
                       snapshot.state == audio::LocalAuditionState::playing;
            }),
            "the agent plays the engine's stream");
    require(eventually([&] { return player->state().status == "playing"; }),
            "and the engine reports it playing");
    require(player->seek_ms(29'000).has_value(), "seeking in a stream reaches the agent");
    require(eventually([&] { return player->state().position_ms >= 28'900; }),
            "and the stream is read from there");
    require(eventually(
                [&] {
                    static_cast<void>(player->advance_if_ended());
                    return player->state().entry == entries[1].entry_id;
                },
                std::chrono::seconds{20}),
            "a streamed track ends and the next follows");
    require(eventually([&] {
                const auto snapshot = kitchen->audition().snapshot();
                return streams_file(snapshot.raw_path, "two.wav");
            }),
            "streamed as well");
    // The engine is on this machine, so nearby: the original,
    // though the agent would take Opus from afar.
    require(kitchen->audition().snapshot().raw_path.find("format=opus") == std::string::npos,
            "a nearby engine streams the original files");
    {
        // One that wants Opus even nearby gets it, at its rate.
        auto porch =
            start_agent(port, "agent-test-token", "porch",
                        trackknife::agent::StreamChoice{
                            .nearby = output::StreamFormat{.bitrate_kbps = 96,
                                                           .codec = output::StreamCodec::opus,
                                                           .sample_rate_cap = {}},
                            .away = std::nullopt});
        require(porch != nullptr && eventually([&] { return porch->registered(); }),
                "an agent wanting Opus registers");
        require(outputs.select("agent:porch").has_value(), "and can be chosen");
        player->replace_queue(entries);
        require(player->play_entry(entries[0].entry_id).has_value(), "playing on it starts");
        require(eventually([&] {
                    const auto path = porch->audition().snapshot().raw_path;
                    return path.starts_with(stream_prefix) &&
                           path.find("format=opus&bitrate=96") != std::string::npos;
                }),
                "and the engine streams it Opus at the rate asked");
        // Each output keeps the volume and ReplayGain it was set
        // to, given back when it plays again -- and kept by the engine.
        require(player->set_volume_percent(40).has_value() &&
                    player->set_replay_gain_mode(audio::ReplayGainMode::off).has_value(),
                "the porch is set quieter, without gain");
        require(outputs.select("agent:kitchen").has_value(), "the first streaming agent again");
        require(player->set_volume_percent(100).has_value() &&
                    player->set_replay_gain_mode(audio::ReplayGainMode::album).has_value(),
                "the kitchen is set to full, with album gain");
        require(outputs.select("agent:porch").has_value(), "the porch again");
        require(eventually([&] {
                    const auto state = player->state();
                    return state.volume_percent == 40 &&
                           state.replay_gain_mode == audio::ReplayGainMode::off;
                }),
                "the porch plays as it was set");
        require(outputs.select("agent:kitchen").has_value(), "and the kitchen");
        require(eventually([&] {
                    const auto state = player->state();
                    return state.volume_percent == 100 &&
                           state.replay_gain_mode == audio::ReplayGainMode::album;
                }),
                "the kitchen plays as it was set");
        const auto kept = workspace->load_engine_state(engine::Outputs::settings_key);
        require(kept && *kept &&
                    (*kept)->find("\"agent:porch\":{\"replay_gain\":\"off\","
                                  "\"volume\":40}") != std::string::npos,
                "the engine keeps what each output was set to");
        porch->stop();
    }

    // A file's own gain tags, no gain from the client: taken up partway
    // through by a restarted agent, the stream starts past the tags, so the
    // engine sends the gain it reads from its copy.
    const auto tagged = engine_root / "tagged.flac";
    require(write_fixture("rich-metadata-long-flac.b64", tagged), "the tagged file is written");
    {
        TagLib::FLAC::File file{tagged.c_str()};
        auto properties = file.properties();
        properties.replace("REPLAYGAIN_TRACK_GAIN", TagLib::String{"-6.00 dB"});
        properties.replace("REPLAYGAIN_TRACK_PEAK", TagLib::String{"0.5"});
        properties.replace("REPLAYGAIN_ALBUM_GAIN", TagLib::String{"-8.00 dB"});
        properties.replace("REPLAYGAIN_ALBUM_PEAK", TagLib::String{"0.5"});
        file.setProperties(properties);
        require(file.save(), "and tagged with ReplayGain");
    }
    auto untold = entry(tagged);
    untold.replay_gain.reset();
    player->replace_queue({untold});
    require(player->play_entry(untold.entry_id).has_value(), "the tagged file plays");
    require(eventually([&] { return kitchen->audition().snapshot().format.has_value(); }),
            "on the streaming agent");
    require(eventually([&] { return player->state().position_ms >= 300; }), "and plays on");
    require(player->pause().has_value(), "and is paused partway through");
    require(eventually([&] { return player->state().status == "paused"; }), "paused");
    kitchen->stop();
    kitchen.reset();
    require(eventually([&] {
                for (const auto& listed : outputs.list()) {
                    if (listed.id == "agent:kitchen") {
                        return !listed.online;
                    }
                }
                return false;
            }),
            "the streaming agent goes away");
    kitchen = start_agent(port, "agent-test-token", "kitchen");
    require(kitchen != nullptr && eventually([&] { return kitchen->registered(); }),
            "and comes back");
    require(eventually([&] {
                const auto snapshot = kitchen->audition().snapshot();
                return snapshot.format.has_value() && applies(*kitchen);
            }),
            "taking the track up at its tagged gain, not at full level");

    kitchen->stop();
    static_cast<void>(player->stop());

    // An engine with speakers of its own and this engine playing on them
    // through its built-in agent: the newest to start playing has them.
    if (auto host = engine::Player::create(); host) {
        (*host)->replace_queue({entry(engine_root / "one.wav")});
        require((*host)->play_entry((*host)->queue().front().entry_id).has_value(),
                "the host plays its own music");
        require(eventually([&] { return (*host)->state().status == "playing"; }), "playing");
        auto built_in = start_agent(port, "agent-test-token", "desk");
        require(built_in != nullptr && eventually([&] { return built_in->registered(); }),
                "its built-in agent registers with the other engine");
        trackknife::agent::SpeakerArbiter arbiter{&**host};
        arbiter.add_guest("the server", *built_in);
        arbiter.start();
        require(outputs.select("agent:desk").has_value(), "the other engine chooses it");
        player->replace_queue(entries);
        require(player->play_entry(entries[0].entry_id).has_value(),
                "and starts playing on those speakers");
        require(eventually([&] { return (*host)->state().status == "paused"; }),
                "the host's own music pauses: the other engine is newest");
        require((*host)->state().speakers_taken_by == "the server", "and it says who took them");
        require((*host)->resume().has_value(), "the host plays again");
        require(eventually([&] {
                    return built_in->audition().snapshot().state ==
                           audio::LocalAuditionState::paused;
                }),
                "now it is newest: the other engine's music pauses here");
        require(eventually([&] { return player->state().status == "paused"; }),
                "and that engine hears so");
        require(eventually([&] { return (*host)->state().speakers_taken_by.empty(); }),
                "the speakers are the host's again");
        arbiter.stop();
        built_in->stop();
        static_cast<void>((*host)->stop());
    }
    static_cast<void>(player->stop());
    (*streams)->stop();
    (*server)->stop();
    std::filesystem::remove_all(directory);
    std::cout << "output agent: 5 scenarios\n";
    return EXIT_SUCCESS;
}
