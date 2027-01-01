// SPDX-License-Identifier: GPL-3.0-only

#include "agent/guests.hpp"
#include "config_methods.hpp"
#include "settings.hpp"
#include "streaming.hpp"
#include "trackknife/core/engine_state.hpp"
#include "trackknife/core/environment.hpp"
#include "trackknife/core/stable_id.hpp"
#include "trackknife/discovery/mdns.hpp"
#include "trackknife/engine/album_arrivals.hpp"
#include "trackknife/engine/artist_images.hpp"
#include "trackknife/engine/catalogue_methods.hpp"
#include "trackknife/engine/change_batch.hpp"
#include "trackknife/engine/local_catalogue.hpp"
#ifdef MELODY_ENABLE_LIBRARY_WATCH
#include "trackknife/engine/library_watch.hpp"
#endif
#include "trackknife/engine/dynamic_rules.hpp"
#include "trackknife/engine/favorites.hpp"
#include "trackknife/engine/file_work_methods.hpp"
#include "trackknife/engine/job_methods.hpp"
#include "trackknife/engine/lastfm.hpp"
#include "trackknife/engine/list_continuation.hpp"
#include "trackknife/engine/list_methods.hpp"
#include "trackknife/engine/listenbrainz.hpp"
#include "trackknife/engine/metadata_services.hpp"
#include "trackknife/engine/naming_methods.hpp"
#include "trackknife/engine/now_playing_methods.hpp"
#include "trackknife/engine/playback_methods.hpp"
#include "trackknife/engine/playback_store.hpp"
#include "trackknife/engine/playlist_folder.hpp"
#include "trackknife/engine/rating_tags.hpp"
#include "trackknife/engine/recorder.hpp"
#include "trackknife/engine/sending.hpp"
#include "trackknife/engine/server.hpp"
#include "trackknife/engine/together.hpp"
#include "trackknife/engine/workspace.hpp"
#include "trackknife/operations/undo_copies.hpp"
#include "trackknife/protocol/client.hpp"
#include "trackknife/protocol/version.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace trackknife::daemon {
namespace {

// SIGINT and SIGTERM write a byte here and main() blocks reading it, so a
// stop is taken up at once rather than at the next turn of a polling loop.
std::array<int, 2> stop_pipe{-1, -1};

void request_stop(int) {
    const char byte = 1;
    // write() is async-signal-safe; a full pipe already holds a stop.
    // Nothing to do here if it fails; a void cast does not quiet GCC's
    // warn_unused_result, a variable does.
    [[maybe_unused]] const auto written = ::write(stop_pipe[1], &byte, 1);
}

[[nodiscard]] bool open_stop_pipe() {
    if (::pipe(stop_pipe.data()) != 0) {
        return false;
    }
    for (const auto fd : stop_pipe) {
        static_cast<void>(::fcntl(fd, F_SETFD, FD_CLOEXEC));
    }
    return true;
}

// The socket systemd listens on for this engine (melodyd.socket),
// handed over as descriptor 3 -- sd_listen_fds(3), read without libsystemd.
// The variables go, so nothing this engine starts takes them for its own.
[[nodiscard]] std::optional<int> activated_socket() {
    const auto* pid = core::environment_variable("LISTEN_PID");
    const auto* fds = core::environment_variable("LISTEN_FDS");
    std::optional<int> socket;
    if (pid != nullptr && fds != nullptr && std::string_view{pid} == std::to_string(::getpid()) &&
        std::string_view{fds} != "0") {
        constexpr int first = 3;
        if (struct stat info{}; ::fstat(first, &info) == 0 && S_ISSOCK(info.st_mode)) {
            socket = first;
        }
    }
    // Read at start, before any thread runs, so none reads the environment
    // while it changes.
    ::unsetenv("LISTEN_PID");     // NOLINT(concurrency-mt-unsafe)
    ::unsetenv("LISTEN_FDS");     // NOLINT(concurrency-mt-unsafe)
    ::unsetenv("LISTEN_FDNAMES"); // NOLINT(concurrency-mt-unsafe)
    return socket;
}

// How the engine ended. A stop asked for with engine.stop exits
// with stopped_on_request, which melodyd.service does not restart after
// (RestartPreventExitStatus); every other end -- engine.restart among them --
// is restarted.
constexpr int stopped_on_request = 64;
std::atomic_int exit_status{EXIT_SUCCESS};

void wait_for_stop() {
    char byte = 0;
    while (::read(stop_pipe[0], &byte, 1) < 0 && errno == EINTR) {
    }
}

// Binding a socket and accepting clients are separate. A healthy engine
// registers all its methods before accepting. A failed catalogue still
// answers engine.info and reports its problem for every other request.
[[nodiscard]] std::unique_ptr<engine::Server> local_listener(protocol::Dispatcher& dispatcher,
                                                             const Settings& settings,
                                                             const std::string& id,
                                                             const std::string& problem = {}) {
    const auto activated = activated_socket();
    protocol::Json info{{"name", settings.engine_name},
                        {"id", id},
                        {"protocol", protocol::protocol_version},
                        {"level", protocol::protocol_level},
                        {"release", MELODY_RELEASE},
                        {"service", activated.has_value() ||
                                        core::environment_variable("INVOCATION_ID") != nullptr}};
    if (!problem.empty()) {
        info["problem"] = problem;
        dispatcher.otherwise([problem](const protocol::Json&) -> core::Result<protocol::Json> {
            return core::fail(core::ErrorCode::database, problem);
        });
    }
    dispatcher.on("engine.info",
                  [info = std::move(info)](const protocol::Json&) -> core::Result<protocol::Json> {
                      return info;
                  });
    auto server = activated ? engine::Server::adopt(*activated, dispatcher)
                            : engine::Server::listen(settings.socket_path, dispatcher);
    if (!server) {
        std::cerr << "melodyd: could not listen on " << settings.socket_path.string() << ": "
                  << server.error().message << "\n";
        return nullptr;
    }
    return std::move(*server);
}

// Who this engine is, across restarts -- minted once and kept in
// its state directory, beside the library and lists it identifies. An id
// that cannot be kept still names the engine for this run, and says so.
[[nodiscard]] std::string stable_engine_id(const std::filesystem::path& state_directory) {
    const auto path = state_directory / "engine-id";
    if (std::ifstream in{path}; in) {
        std::string text;
        std::getline(in, text);
        if (auto kept = core::StableId::parse(text); kept) {
            return kept->to_string();
        }
    }
    auto minted = core::StableId::random().to_string();
    const auto partial = state_directory / "engine-id.partial";
    std::error_code error;
    if (std::ofstream out{partial, std::ios::trunc};
        out && (out << minted << '\n') && out.flush()) {
        out.close();
        std::filesystem::rename(partial, path, error);
    } else {
        error = std::make_error_code(std::errc::io_error);
    }
    if (error) {
        std::cerr << "melodyd: could not keep this engine's id in " << path.string()
                  << "; clients will see a new engine next time\n";
    }
    return minted;
}

// One database: catalogue, ratings, history, lists and the operation journals
// share a schema and a file. The name is the one Trackknife gave it.
constexpr std::string_view database_filename{"lists.sqlite"};

// Held for the engine's lifetime. Two engines on one database would both
// play, both scan and both answer for the same ratings; and two started at
// once for one socket can each find it stale and take it from the other. The
// kernel drops a flock when the process dies, so a crash leaves nothing to
// clean up.
[[nodiscard]] bool hold_lock(const std::filesystem::path& path) {
    const auto descriptor = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (descriptor < 0) {
        return false;
    }
    if (::flock(descriptor, LOCK_EX | LOCK_NB) != 0) {
        ::close(descriptor);
        return false;
    }
    return true; // Deliberately never closed.
}

[[nodiscard]] std::filesystem::path default_socket_path() {
    if (const auto* runtime = core::environment_variable("XDG_RUNTIME_DIR")) {
        return std::filesystem::path{runtime} / "melodyd.sock";
    }
    return std::filesystem::temp_directory_path() / "melodyd.sock";
}

constexpr const char* default_listen = "0.0.0.0:6603";
constexpr const char* default_http = "0.0.0.0:6604";

// The rates given, each else its default.
[[nodiscard]] agent::StreamChoice stream_choice(const std::optional<int> nearby_kbps,
                                                const std::optional<int> away_kbps) {
    agent::StreamChoice choice;
    if (nearby_kbps) {
        choice.nearby = agent::format_for_kbps(*nearby_kbps);
    }
    if (away_kbps) {
        choice.away = agent::format_for_kbps(*away_kbps);
    }
    return choice;
}

using GuestEndpoints = std::vector<std::pair<PlayFor, protocol::Endpoint>>;

// Resolve credentials and explicit destinations before opening the database.
[[nodiscard]] std::optional<GuestEndpoints> prepare(Settings& settings) {
    const auto load = [](const std::string& path, std::string& password) {
        if (path.empty()) {
            return true;
        }
        auto read = protocol::read_password_file(path);
        if (!read) {
            std::cerr << "melodyd: " << read.error().message << "\n";
            return false;
        }
        password = std::move(*read);
        return true;
    };
    auto& defaults = settings.play_for_defaults;
    const auto load_targets = [&load](auto& targets) {
        for (auto& target : targets) {
            if (!load(target.password_file, target.password)) {
                return false;
            }
        }
        return true;
    };
    if (!load(settings.password_file, settings.password) ||
        !load(defaults.password_file, defaults.password) ||
        !load(settings.agent_password_file, settings.agent_password) ||
        !load_targets(settings.play_fors) || !load_targets(settings.engines)) {
        return std::nullopt;
    }
    if (!settings.listen_address.empty() && settings.password.empty()) {
        std::cerr << "melodyd: --listen needs --password or --password-file: every TCP "
                     "connection must give it\n";
        return std::nullopt;
    }
    if (defaults.password.empty()) {
        defaults.password = settings.password;
    }
    GuestEndpoints guest_endpoints;
    for (auto target : settings.play_fors) {
        if (target.name.empty()) {
            target.name = defaults.name;
        }
        if (target.password.empty()) {
            target.password = defaults.password;
        }
        if (!target.nearby_kbps) {
            target.nearby_kbps = defaults.nearby_kbps;
        }
        if (!target.away_kbps) {
            target.away_kbps = defaults.away_kbps;
        }
        auto endpoint = protocol::Endpoint::parse(target.address, target.password);
        if (!endpoint) {
            std::cerr << "melodyd: --play-for wants HOST:PORT or a socket path\n";
            return std::nullopt;
        }
        if (endpoint->tcp() && target.password.empty()) {
            // Not fatal: the engine is still this machine's player. But the
            // other one will refuse it, and that should be said here.
            std::cerr << "melodyd: --play-for " << target.address
                      << " has no password; that engine will refuse this one\n";
        }
        guest_endpoints.emplace_back(std::move(target), std::move(*endpoint));
    }

    if (settings.engine_name.empty()) {
        // What clients call this engine: its machine, unless told otherwise.
        std::array<char, 256> host{};
        settings.engine_name =
            ::gethostname(host.data(), host.size()) == 0 ? host.data() : "melodyd";
    }

    return guest_endpoints;
}

// Explicit ports must bind. If the default TCP port is taken, keep
// serving the local socket and skip the default HTTP listener too.
struct Network {
    std::unique_ptr<engine::Server> local;

    std::unique_ptr<engine::Server> tcp_server{};
    bool listen_by_default{false};

    engine::EventSink sink() const {
        if (!tcp_server) {
            return local->sink();
        }
        return [unix_sink = local->sink(), tcp_sink = tcp_server->sink()](const auto& event) {
            unix_sink(event);
            tcp_sink(event);
        };
    }

    // Only the client that started a job sees its result. Every client sees completion.
    engine::AddressedSink addressed() const {
        return
            [this](const auto& everyone, const std::uint64_t recipient, const auto& for_recipient) {
                local->publish_addressed(everyone, recipient, for_recipient);
                if (tcp_server) {
                    tcp_server->publish_addressed(everyone, recipient, for_recipient);
                }
            };
    }

    std::unique_ptr<discovery::Announcer> announce(const std::string& engine_name,
                                                   const std::string& engine_id,
                                                   const engine::StreamServer* streams) const {
        if (tcp_server) {
            auto announced = discovery::Announcer::start(discovery::Advertisement{
                .instance = engine_name,
                .port = tcp_server->port(),
                .txt = {{"id", engine_id},
                        {"proto", "1"},
                        // Always wanted now; kept for clients that read it.
                        {"auth", "1"},
                        {"http", streams ? std::to_string(streams->port()) : std::string{}}}});
            if (announced) {
                return std::move(*announced);
            }
            std::cerr << "melodyd: not announced on the network: " << announced.error().message
                      << "\n";
        }
        return {};
    }

    bool bind(Settings& settings, protocol::Dispatcher& dispatcher) {
        auto& listen_address = settings.listen_address;
        auto& http_address = settings.http_address;
        auto& local_only = settings.local_only;
        const auto& password = settings.password;
        if (!local_only && listen_address.empty() && password.empty()) {
            std::cerr << "melodyd: no --password, so not on the network; this machine only\n";
            local_only = true;
        }
        listen_by_default = !local_only && listen_address.empty();
        if (listen_by_default) {
            listen_address = default_listen;
            if (http_address.empty()) {
                http_address = default_http;
            }
        }
        if (listen_address.empty()) {
            return true;
        }
        const auto endpoint = protocol::Endpoint::parse(listen_address, {});
        if (!endpoint || !endpoint->tcp()) {
            std::cerr << "melodyd: --listen wants HOST:PORT, got " << listen_address << "\n";
            return false;
        }
        auto listening =
            engine::Server::listen_tcp(endpoint->host, endpoint->port, dispatcher, password);
        if (!listening && listen_by_default) {
            std::cerr << "melodyd: " << listen_address << " is taken (" << listening.error().message
                      << "); this machine only\n";
            http_address.clear();
        } else if (!listening) {
            std::cerr << "melodyd: could not listen on " << listen_address << ": "
                      << listening.error().message << "\n";
            return false;
        } else {
            tcp_server = std::move(*listening);
            std::cerr << "melodyd: listening on " << endpoint->describe() << " (with a password)\n";
        }
        return true;
    }
};

// Explicit and discovered guests share this player's speakers. The
// arbiter must stop polling them before any of the agents goes away.
struct GuestPlayback {
    explicit GuestPlayback(engine::Player& player) : arbiter(&player) {}

    std::vector<std::pair<std::string, std::unique_ptr<agent::Agent>>> guest_agents;
    agent::SpeakerArbiter arbiter;
    std::unique_ptr<agent::Guests> guests;

    bool configure(const Settings& settings, const std::string& engine_id,
                   const GuestEndpoints& guest_endpoints) {
        const auto agent_for_all = settings.agent.value_or(!settings.password.empty());
        const auto agent_nearby_kbps = settings.agent_nearby_kbps;
        const auto agent_away_kbps = settings.agent_away_kbps;
        const auto& engine_name = settings.engine_name;
        for (const auto& [target, endpoint] : guest_endpoints) {
            auto audition = audio::LocalAuditionService::create();
            if (!audition) {
                std::cerr << "melodyd: no audio here to play " << target.address
                          << " on: " << audition.error().message << "\n";
                continue;
            }
            static_cast<void>((*audition)->refresh_output_devices());
            auto made = agent::Agent::create(
                agent::AgentConfig{.server = endpoint,
                                   .name = engine_name,
                                   .stream = stream_choice(target.nearby_kbps, target.away_kbps)},
                std::move(*audition));
            if (!made) {
                std::cerr << "melodyd: cannot play for " << target.address << ": "
                          << made.error().message << "\n";
                continue;
            }
            arbiter.add_guest(target.name.empty() ? endpoint.describe() : target.name, **made);
            guest_agents.emplace_back(endpoint.describe(), std::move(*made));
        }

        // Listed engines, played for -- by their address while the
        // network does not find them -- or left out.
        std::vector<agent::ListedEngine> listed;
        for (const auto& engine : settings.engines) {
            std::optional<protocol::Endpoint> address;
            if (engine.address) {
                address = protocol::Endpoint::parse(*engine.address, engine.password);
                if (!address || !address->tcp()) {
                    std::cerr << "melodyd: " << engine.where << ": [engine " << engine.name
                              << "] wants its address as HOST:PORT, got " << *engine.address
                              << "\n";
                    return false;
                }
            }
            std::optional<agent::StreamChoice> stream;
            if (engine.nearby_kbps || engine.away_kbps) {
                stream = stream_choice(engine.nearby_kbps ? engine.nearby_kbps : agent_nearby_kbps,
                                       engine.away_kbps ? engine.away_kbps : agent_away_kbps);
            }
            listed.push_back(agent::ListedEngine{
                .name = engine.name,
                .address = std::move(address),
                .stream = stream,
                .password = engine.password,
                // An engine listed with its address is one to play for; one
                // without is played for as every other is, unless it says.
                .play = engine.agent.value_or(engine.address.has_value() || agent_for_all)});
        }
        const bool any_listed_played = std::ranges::any_of(
            listed, [](const auto& engine) { return engine.play && engine.address; });
        if (agent_for_all || any_listed_played) {
            std::vector<std::string> addresses;
            addresses.reserve(settings.play_fors.size());
            for (const auto& target : settings.play_fors) {
                addresses.push_back(target.address);
            }
            guests = std::make_unique<agent::Guests>(
                agent::Guests::Config{.name = engine_name,
                                      .password = settings.agent_password.empty()
                                                      ? settings.play_for_defaults.password
                                                      : settings.agent_password,
                                      .own_id = engine_id,
                                      .already = std::move(addresses),
                                      .stream = stream_choice(agent_nearby_kbps, agent_away_kbps),
                                      .listed = std::move(listed),
                                      .play_found = agent_for_all},
                arbiter);
        }
        return true;
    }

    void start(const std::string& engine_name) {
        if (guests && guests->start()) {
            std::cerr << "melodyd: playing for the engines on the network as \"" << engine_name
                      << "\"\n";
        }
        if (guests || !guest_agents.empty()) {
            arbiter.start();
        }
        for (const auto& [described, agent] : guest_agents) {
            agent->start();
            std::cerr << "melodyd: playing for " << described << " as \"" << engine_name << "\"\n";
        }
    }

    void stop() {
        arbiter.stop();
        if (guests) {
            guests->stop();
        }
        for (const auto& guest : guest_agents) {
            guest.second->stop();
        }
    }
};

void usage() {
    std::cerr
        << "usage: melodyd [--config FILE] [--socket PATH] [--state DIR]\n"
        << "               [--listen HOST:PORT | --local-only]\n"
        << "               [--name NAME] [--password PASS | --password-file FILE]\n"
        << "               [--http HOST:PORT]\n"
        << "               [--play-for HOST:PORT [--play-for-name NAME]\n"
        << "                [--play-for-password PASS | --play-for-password-file FILE]\n"
        << "                [--play-for-bitrate-nearby KBPS] [--play-for-bitrate-away KBPS]]\n"
        << "               [--agent | --no-agent] [--agent-password PASS]\n"
        << "               [--agent-stream-home STREAM] [--agent-stream-away STREAM]\n"
        << "\n"
        << "Every option but --config and --play-for can be set in melodyd.conf, as\n"
        << "\"name = gemenon\" -- \"agent = yes\" for a switch -- and an engine played for\n"
        << "as an [engine NAME] section with its address. An option given here wins.\n"
        << "\n"
        << "  --config FILE  the settings to read (default $MELODYD_CONFIG, else\n"
        << "                 " << default_config_path().string() << ")\n"
        << "  --socket PATH  where to listen (default $XDG_RUNTIME_DIR/melodyd.sock)\n"
        << "  --state DIR    where the database lives (default $MELODY_STATE_DIR, else\n"
        << "                 $XDG_DATA_HOME/melody/engine)\n"
        << "  --name NAME    what clients call this engine (default: the host name)\n"
        << "  --listen HOST:PORT\n"
        << "                 where to accept TCP connections, from clients and output\n"
        << "                 agents (default 0.0.0.0:6603, streams on 0.0.0.0:6604, when\n"
        << "                 a password is set); the engine is announced there to be\n"
        << "                 found by name. Needs a password.\n"
        << "  --local-only   no TCP and no streams by default: this machine's socket\n"
        << "                 only, unless --listen or --http names them. The default\n"
        << "                 without a password.\n"
        << "  --password PASS, --password-file FILE\n"
        << "                 the password every TCP connection must give, the same on\n"
        << "                 every agent and client. There is no TLS: on an untrusted\n"
        << "                 network use WireGuard, or put a TLS proxy in front of a\n"
        << "                 loopback --listen.\n"
#if MELODY_ENABLE_UPNP
        << "  --upnp [--upnp-interface NAME]\n"
        << "      Discover UPnP renderers (requires a LAN-reachable --http listener).\n"
#endif
        << "  --http HOST:PORT\n"
        << "                 serve the music being played to output agents, which\n"
        << "                 stream everything they play. Only what\n"
        << "                 the queue holds is served -- converted to Opus for an agent\n"
        << "                 that asks, and to clients with a ticket (offline copies).\n"
        << "  --transcode-cache MB\n"
        << "                 how much converted music to keep for streams and\n"
        << "                 downloads (default 2048)\n"
        << "  --play-for HOST:PORT\n"
        << "                 let another engine play on this machine's speakers, as an\n"
        << "                 output agent built in -- no melody-agent needed here. The\n"
        << "                 newest to start playing gets the speakers; the other pauses.\n"
        << "                 Given again, for each engine; the --play-for-* options after\n"
        << "                 one are its, those before any are every one's.\n"
        << "  --play-for-name NAME\n"
        << "                 what to call that engine when it takes them (default: its\n"
        << "                 address)\n"
        << "  --play-for-password PASS, --play-for-password-file FILE\n"
        << "                 its password (default: this engine's own)\n"
        << "  --play-for-bitrate-nearby KBPS, --play-for-bitrate-away KBPS\n"
        << "                 what it streams here when it is on this machine's own\n"
        << "                 network, and when it is reached through a VPN or a router:\n"
        << "                 0 for the original files, else Opus at 16 to 512 kbps\n"
        << "                 (default: 0 nearby, 128 away)\n"
        << "  --agent, --no-agent\n"
        << "                 play for every other engine found on the network, on this\n"
        << "                 machine's speakers: no melody-agent needed. Engines listening\n"
        << "                 on the network (--listen) announce themselves to be found.\n"
        << "                 On by default when this engine has a password.\n"
        << "  --agent-password PASS, --agent-password-file FILE\n"
        << "                 for the engines it plays for (default: --play-for's, else\n"
        << "                 this engine's own)\n"
        << "  --agent-stream-home STREAM, --agent-stream-away STREAM\n"
        << "                 what is asked streamed here on this machine's own network,\n"
        << "                 and through a VPN or a router: original, or opus and a bit\n"
        << "                 rate from 16 to 512 (default: original at home, opus 128\n"
        << "                 away)\n"
        << "\n"
        << "Speaks protocol v1: one JSON object per line. Try:\n"
        << "  echo '{\"id\":1,\"method\":\"catalogue.roots\"}' | nc -UN -w2 "
        << default_socket_path().string() << "\n"
        << "\n"
        << "A half-closed connection stays open, because a client that has\n"
        << "finished sending is usually still listening -- that is how job\n"
        << "events reach the client that submitted the job. So give nc a read\n"
        << "timeout (-w) or it will wait for an engine that has nothing more\n"
        << "to say.\n";
}

// Only watch and release old undo copies while clients can be served.
// Join both workers before shutting down the services they notify.
void watch_until_stopped([[maybe_unused]] engine::LocalCatalogue& catalogue, bool watch_library,
                         const std::filesystem::path& database,
                         const std::vector<operations::UndoRequest>& left_undo_copies) {
#ifdef MELODY_ENABLE_LIBRARY_WATCH
    engine::LibraryWatch library_watch{catalogue};
    if (watch_library) {
        library_watch.start();
    }
#else
    if (watch_library) {
        std::cerr << "melodyd: the library is not watched for changes on this system; "
                     "Refresh finds them\n";
    }
#endif

    core::CancellationSource tidying_stopped;
    std::thread tidying{[&database, &left_undo_copies, token = tidying_stopped.token()] {
        engine::tidy_undo_copies(database, left_undo_copies, token);
    }};

    wait_for_stop();

    tidying_stopped.request_cancellation();
    tidying.join();
}

int serve(Settings& settings, const GuestEndpoints& guest_endpoints) {
    const auto& state_directory = settings.state_directory;
    const auto& socket_path = settings.socket_path;
    const auto& engine_name = settings.engine_name;
    std::error_code ignored;
    std::filesystem::create_directories(state_directory, ignored);
    if (!hold_lock(state_directory / "engine.lock")) {
        std::cerr << "melodyd: another engine is using " << state_directory.string() << "\n";
        return EXIT_FAILURE;
    }
    if (!hold_lock(std::filesystem::path{socket_path.string() + ".lock"})) {
        std::cerr << "melodyd: another engine is starting on " << socket_path.string() << "\n";
        return EXIT_FAILURE;
    }

    // Both views of the one database are opened eagerly, so a migration
    // failure surfaces now rather than in the response to some client's first
    // request.
    const auto database = state_directory / database_filename;
    protocol::Dispatcher dispatcher;
    engine::LocalCatalogue catalogue{database};
    if (const auto prepared = catalogue.prepare(); !prepared) {
        std::cerr << "melodyd: could not open the catalogue: " << prepared.error().message << "\n";
        const auto problem = "The engine on " + engine_name +
                             " cannot open its database: " + prepared.error().message;
        auto listener =
            local_listener(dispatcher, settings, stable_engine_id(state_directory), problem);
        if (!listener) {
            return EXIT_FAILURE;
        }
        listener->start();
        wait_for_stop();
        listener->stop();
        return exit_status.load();
    }
    auto workspace = engine::Workspace::open(database);
    if (!workspace) {
        std::cerr << "melodyd: could not open the workspace: " << workspace.error().message << "\n";
        return EXIT_FAILURE;
    }

    if (const auto result = engine::PlaybackStore::consolidate(*workspace); !result) {
        std::cerr << "melodyd: could not recover speaker queues: " << result.error().message
                  << "\n";
        return EXIT_FAILURE;
    }
    const auto engine_id = stable_engine_id(state_directory);
    Network network{local_listener(dispatcher, settings, engine_id)};
    if (!network.local || !network.bind(settings, dispatcher)) {
        return EXIT_FAILURE;
    }

    // A machine with no audio device still plays: through output agents.
    // Its player keeps the queue and plays nothing until one is
    // chosen, rather than the engine going without playback at all.
    std::unique_ptr<engine::Player> player;
    if (auto local = engine::Player::create()) {
        player = std::move(*local);
    } else {
        std::cerr << "melodyd: no audio output here (" << local.error().message
                  << "); playing through output agents only\n";
        player = engine::Player::create_without_audio();
    }
    // Its melodyd.conf over the protocol, and a restart to use it:
    // a stop, answered first, for the service manager to start it again.
    register_config_methods(dispatcher, settings, [](const bool for_good) {
        exit_status.store(for_good ? stopped_on_request : EXIT_SUCCESS);
        std::thread{[] {
            std::this_thread::sleep_for(std::chrono::milliseconds{200});
            request_stop(0);
        }}.detach();
    });

    const auto sink = network.sink();
    // Install the observer before the first writer starts. All writers join
    // before the batch and album workers, which in turn join before the servers.
    const auto* named = core::environment_variable("MELODY_ALBUM_SETTLE_SECONDS");
    const auto seconds = named != nullptr ? std::atoi(named) : 30;
    engine::AlbumArrivals arrivals{catalogue, sink,
                                   std::chrono::seconds{std::clamp(seconds, 0, 3'600)}};
    engine::CatalogueChangeBatch batch{sink};
    // The tagger's online lookups, made here for this engine's files, and the
    // photos of its library's artists.
    engine::MetadataServices metadata_services{database, state_directory};
    engine::ArtistImages artist_images{
        state_directory, metadata_services, catalogue, *workspace, {}, sink};
    catalogue.observe([&batch, &arrivals, &artist_images](const engine::CatalogueChange& change) {
        batch.add(change);
        arrivals.changed();
        artist_images.look_again();
    });

    engine::RatingTags rating_tags{database, catalogue, *workspace};
    engine::register_rating_tag_methods(dispatcher, rating_tags);
    engine::register_catalogue_methods(
        dispatcher, catalogue, sink,
        [&player](const std::string& raw_path) { return player->holds(raw_path); },
        [&rating_tags](const std::string& hash, bool album, unsigned rating) {
            rating_tags.rated(hash, album, rating);
        });
    const auto& tcp_server = network.tcp_server;
    Streaming streaming{catalogue};
    if (!streaming.bind(settings, network.listen_by_default, tcp_server.get(), dispatcher)) {
        return EXIT_FAILURE;
    }
    // What the engine plays on -- its own audio and any output
    // agents. Select the output only after restoring the queue below.
    engine::Outputs outputs{*player,     std::move(streaming.agent_paths),
                            &*workspace, sink,
                            engine_name, streaming.media.get()};
    engine::register_playback_methods(dispatcher, *player, &catalogue, &outputs);
    engine::register_now_playing_methods(dispatcher, catalogue, *player);

    // Last.fm for what this engine plays, with its session handed over by a
    // client (lastfm.set_session); it scrobbles with every window closed.
    // Made before the jobs, which ask it and are stopped first.
    engine::LastFm lastfm{*player, catalogue, state_directory / "lastfm.json"};
    // ListenBrainz, or a server speaking its API, likewise
    // (listenbrainz.set_account).
    engine::ListenBrainz listenbrainz{*player, catalogue, state_directory / "listenbrainz.json"};
    // What an auto queue's rule picks -- from the library, or
    // what Last.fm suggests that the library has.
    engine::DynamicPicker dynamic_picker{
        *workspace, catalogue,
        [&lastfm](const std::string& method,
                  const std::vector<std::pair<std::string, std::string>>& params,
                  const std::size_t limit) { return lastfm.suggestions(method, params, limit); }};
    engine::JobCatalog job_catalogue;
    engine::register_dynamic_rule_jobs(job_catalogue, dynamic_picker);
    engine::register_catalogue_jobs(job_catalogue, catalogue);
    // The saved lists are the files in the playlist folder; every
    // change to a list is written to its file, so lists announce through it.
    engine::PlaylistFolder playlist_folder{*workspace, catalogue,
                                           state_directory / "playlists.json", sink};
    const auto list_sink = playlist_folder.list_sink();
    // A file moved here is followed, in the same commit, by the
    // workspace, the library, the lists and the queue.
    const auto follow_moves = engine::follow_moves(*workspace, catalogue, player.get(), list_sink);
    engine::register_file_work_jobs(
        job_catalogue, database, catalogue, follow_moves,
        [&workspace, &catalogue] { return engine::kept_folders(*workspace, &catalogue); });
    // Conversion where the files are, as melody-cli convert asks it.
    const auto held_conversions = state_directory / "converted";
    engine::register_convert_jobs(job_catalogue, catalogue, held_conversions);
    engine::register_convert_methods(dispatcher, held_conversions);
    // Restore the configured backup location before recovering any interrupted writes.
    operations::set_undo_copy_folder(engine::undo_copy_folder(*workspace, database));
    auto file_work_recovery = engine::recover_file_work(database, catalogue, follow_moves);
    // Conversions held by a client from before: nobody puts them in place now.
    // After recovery, which may have been of one of them.
    std::error_code left;
    std::filesystem::remove_all(held_conversions, left);
    // Undo copies left from before -- by a tagger that never said
    // it closed -- are let go of once clients are answered, not before.
    const auto left_undo_copies = engine::kept_undo_copies(database);
    // How long the files writes replaced are kept, as clients set it.
    engine::register_backup_methods(dispatcher, database, *workspace);
    if (file_work_recovery.error) {
        std::cerr << "melodyd: could not recover interrupted file work: "
                  << file_work_recovery.error->message << "\n";
    } else if (file_work_recovery.recovered > 0U) {
        std::cerr << "melodyd: recovered " << file_work_recovery.recovered
                  << " interrupted file operation(s)\n";
    }
    // Artwork a client hands over is kept here until written.
    engine::clean_artwork_staging(state_directory / "artwork-staging");
    engine::register_artwork_methods(dispatcher, state_directory / "artwork-staging");
    engine::register_metadata_service_jobs(job_catalogue, metadata_services);
    engine::register_artist_image_methods(dispatcher, artist_images);
    engine::register_artist_image_jobs(job_catalogue, artist_images);
    engine::register_metadata_service_methods(dispatcher, metadata_services, &artist_images);
    engine::register_file_work_methods(dispatcher, database, std::move(file_work_recovery));
    // Files on their way to another engine's library, and those arriving.
    engine::register_send_jobs(job_catalogue);
    engine::register_outbox_methods(
        dispatcher, state_directory / "outbox",
        [&workspace, &player, list_sink](const std::vector<std::string>& sent) {
            engine::drop_from_lists(*workspace, *player, list_sink, sent);
        });
    // The engine's lists, working and saved, for every client.
    engine::register_list_methods(dispatcher, *workspace, list_sink, *player, &catalogue, &outputs);
    engine::register_playlist_folder_methods(dispatcher, playlist_folder);
    // The favourite tracks, a playlist like any other.
    engine::register_favorite_methods(dispatcher, *workspace, list_sink, *player, &catalogue);
    playlist_folder.start(std::chrono::seconds{5});
    // Lists continue by their rules even with every window closed.
    engine::DynamicRules dynamic_rules{*workspace, sink};
    // Jobs join on destruction. Keep every service they call alive until then.
    engine::JobRegistry jobs{sink, network.addressed()};
    engine::register_job_methods(dispatcher, jobs, job_catalogue);
    engine::register_dynamic_rule_methods(dispatcher, dynamic_rules, dynamic_picker, catalogue,
                                          *player, jobs, &outputs);
    engine::ListContinuation continuation{*workspace, catalogue, dynamic_rules, sink};
    engine::register_list_continuation_methods(dispatcher, continuation);
    // Naming layouts (Trackknife's, copied here) and this engine's
    // move destinations.
    engine::register_naming_methods(dispatcher, *workspace, sink, &catalogue);

    engine::PlaybackWatcher watcher{*player, sink};
    watcher.set_tick([&continuation, &player] { static_cast<void>(continuation.tick(*player)); });
    watcher.start();
    engine::Recorder recorder{
        *player, *workspace, std::chrono::milliseconds{1000}, [sink](const std::string& raw_path) {
            sink(protocol::Event{
                .name = "catalogue.listened",
                .data = protocol::Json{{"path", protocol::encode_raw_path(raw_path)}}});
        }};
    recorder.start();
    engine::PlaybackStore playback_store{*player, *workspace};
    if (playback_store.restore()) {
        std::cerr << "melodyd: restored " << player->queue().size() << " queued entries, paused\n";
    }
    playback_store.start();
    // Restore the queue before following its rule and choosing an output.
    engine::follow_queue_rule(dynamic_rules, *player);

    engine::register_output_methods(dispatcher, outputs);
    const auto admit = [&outputs](const protocol::Json& params, const int descriptor) {
        outputs.admit(params, descriptor);
    };
    network.local->on_agent(admit);
    if (tcp_server) {
        tcp_server->on_agent(admit);
    }
    if (!streaming.configure(outputs)) {
        return EXIT_FAILURE;
    }
    outputs.restore();

    engine::register_lastfm_methods(dispatcher, lastfm);
    lastfm.start();
    engine::register_listenbrainz_methods(dispatcher, listenbrainz);
    listenbrainz.start();

    // Listening together -- hosting a room, or following one --
    // with every window closed.
    engine::Together together{*player, catalogue, sink, state_directory / "together",
                              streaming.transcodes.get()};
    engine::register_together_methods(dispatcher, together);
    // Back into the room it was in when it stopped -- an update, a restart.
    together.resume();
    artist_images.start_fetching();

    GuestPlayback guests{*player};
    if (!guests.configure(settings, engine_id, guest_endpoints)) {
        return EXIT_FAILURE;
    }
    auto announcer = network.announce(engine_name, engine_id, streaming.streams.get());
    network.local->start();
    if (tcp_server) {
        tcp_server->start();
    }
    streaming.start();
    guests.start(engine_name);
    std::cerr << "melodyd: listening on " << socket_path.string() << "\n"
              << "melodyd: database " << database.string() << "\n";

    watch_until_stopped(catalogue, settings.watch_library, database, left_undo_copies);

    std::cerr << "melodyd: stopping\n";
    streaming.stop_discovery();
    announcer.reset();
    guests.stop();
    // Stop sampling before the player goes away. The store saves the last position.
    recorder.stop();
    playback_store.stop();
    watcher.stop();
    lastfm.stop();
    listenbrainz.stop();
    // Kept, not left: an engine restarting comes back into its room.
    together.suspend();
    if (streaming.streams) {
        streaming.streams->stop();
    }
    if (tcp_server) {
        tcp_server->stop();
    }
    network.local->stop();
    return exit_status.load();
}

} // namespace

int run(int argc, char** argv) {
    // A stop is heard from the first moment: one that came while the engine
    // was still starting -- a restart, systemctl -- killed it outright, before
    // it could save anything, take its socket away or let its lock go. Now it
    // starts, then stops as asked.
    if (!open_stop_pipe()) {
        std::cerr << "melodyd: cannot wait for a stop: " << std::generic_category().message(errno)
                  << "\n";
        return EXIT_FAILURE;
    }
    std::signal(SIGINT, request_stop);
    std::signal(SIGTERM, request_stop);
    // A client hanging up must not take the engine with it.
    std::signal(SIGPIPE, SIG_IGN);

    // melodyd.conf, then the command line over it.
    const std::vector<std::string_view> arguments(argv + 1, argv + argc);
    Settings defaults;
    defaults.socket_path = default_socket_path();
    defaults.state_directory = core::default_engine_state_directory();
    auto given = read_settings(arguments, std::move(defaults));
    if (!given) {
        std::cerr << "melodyd: " << given.error().message << "\n";
        if (given.error().message.starts_with("unrecognised argument")) {
            std::cerr << "\n";
            usage();
        }
        return EXIT_FAILURE;
    }
    if (given->help) {
        usage();
        return EXIT_SUCCESS;
    }
    auto& settings = *given;
    for (const auto& note : settings.notes) {
        std::cerr << "melodyd: " << note << "\n";
    }
    if (settings.config_file) {
        std::cerr << "melodyd: settings from " << settings.config_file->string() << "\n";
    }
#if !MELODY_ENABLE_UPNP
    if (settings.upnp_enabled) {
        std::cerr << "melodyd: built without UPnP; upnp is left out\n";
    }
#endif
    auto endpoints = prepare(settings);
    return endpoints ? serve(settings, *endpoints) : EXIT_FAILURE;
}

} // namespace trackknife::daemon

int main(int argc, char** argv) {
    try {
        return trackknife::daemon::run(argc, argv);
    } catch (const std::exception& error) {
        std::cerr << "melodyd: " << error.what() << "\n";
    } catch (...) {
        std::cerr << "melodyd: an unknown error\n";
    }
    return EXIT_FAILURE;
}
