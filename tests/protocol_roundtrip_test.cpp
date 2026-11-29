// SPDX-License-Identifier: GPL-3.0-only

// ADR-0222: the client and the server against each other. Up to now each half
// has been tested against a hand-written counterpart; this is the first time
// both real implementations meet, which is where a disagreement about the
// contract would actually show.

#include "test_checks.hpp"
#include "trackknife/core/posix.hpp"
#include "trackknife/engine/server.hpp"
#include "trackknife/protocol/client.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {

namespace protocol = trackknife::protocol;
namespace engine = trackknife::engine;
namespace core = trackknife::core;

using checks::require;

void calls_and_errors_survive_the_round_trip(const std::filesystem::path& path) {
    protocol::Dispatcher dispatcher;
    dispatcher.on("echo", [](const protocol::Json& params) -> core::Result<protocol::Json> {
        return params;
    });
    dispatcher.on("fails", [](const protocol::Json&) -> core::Result<protocol::Json> {
        return std::unexpected(core::Error{.code = core::ErrorCode::conflict,
                                           .message = "a stale revision",
                                           .context = {{.key = "revision", .value = "7"}}});
    });
    // Deliberately slow, to prove a later call can overtake it.
    dispatcher.on("slow", [](const protocol::Json&) -> core::Result<protocol::Json> {
        // Long enough that the margins below survive a loaded machine:
        // the suite runs these in parallel with everything else.
        std::this_thread::sleep_for(std::chrono::milliseconds{600});
        return protocol::Json{{"slow", true}};
    });

    auto server = engine::Server::listen(path, dispatcher);
    require(server.has_value(), "the engine binds");
    (*server)->start();

    auto client = protocol::Client::connect(path);
    require(client.has_value(), "the client connects");

    const auto echoed = (*client)->call("echo", protocol::Json{{"value", 41}});
    require(echoed.has_value(), "an ordinary call succeeds");
    require(echoed->at("value") == 41, "and carries its params back");

    // The error's code and context cross intact, so a client can act on the
    // code rather than parsing prose.
    const auto failed = (*client)->call("fails");
    require(!failed, "a failing call reports failure");
    require(failed.error().code == core::ErrorCode::conflict, "with the code the engine used");
    require(failed.error().context.size() == 1U, "and its context");
    require(failed.error().context[0].key == "revision", "naming what was stale");

    const auto unknown = (*client)->call("nope");
    require(!unknown, "an unknown method fails");
    require(unknown.error().code == core::ErrorCode::unsupported, "as unsupported");

    // One connection serves its requests in order, because the engine
    // dispatches on the connection's own thread. A slow handler therefore
    // delays the next request on that connection -- which is why ADR-0220
    // makes long work a job rather than a slow handler, and why this is a
    // constraint on handlers rather than a flaw in the framing.
    // Observed by how long the second call waits rather than by a flag: both
    // responses arrive back to back, so which thread sets a flag first is a
    // race even when the response order is not.
    std::thread slow{
        [&] { require((*client)->call("slow").has_value(), "the slow call answers"); }};
    std::this_thread::sleep_for(std::chrono::milliseconds{20});
    const auto behind_started = std::chrono::steady_clock::now();
    const auto fast = (*client)->call("echo", protocol::Json{{"value", 1}});
    const auto behind_waited = std::chrono::steady_clock::now() - behind_started;
    require(fast.has_value(), "a call behind a slow one still answers");
    require(behind_waited > std::chrono::milliseconds{300},
            "but waits for the slow one ahead of it on the same connection");
    slow.join();

    // A client that genuinely needs concurrency opens a second connection,
    // which is served by its own thread.
    auto second = protocol::Client::connect(path);
    require(second.has_value(), "a second connection is allowed");
    std::thread blocker{[&] { static_cast<void>((*client)->call("slow")); }};
    std::this_thread::sleep_for(std::chrono::milliseconds{20});
    const auto concurrent_started = std::chrono::steady_clock::now();
    const auto concurrent = (*second)->call("echo", protocol::Json{{"value", 2}});
    const auto concurrent_waited = std::chrono::steady_clock::now() - concurrent_started;
    require(concurrent.has_value(), "the second connection answers");
    require(concurrent_waited < std::chrono::milliseconds{250},
            "without waiting for the first connection's slow call");
    blocker.join();

    (*server)->stop();
}

void events_reach_the_client(const std::filesystem::path& path) {
    protocol::Dispatcher dispatcher;
    auto server = engine::Server::listen(path, dispatcher);
    require(server.has_value(), "the engine binds");
    (*server)->start();

    auto client = protocol::Client::connect(path);
    require(client.has_value(), "the client connects");

    std::mutex mutex;
    std::vector<protocol::Event> seen;
    (*client)->on_event([&](const protocol::Event& event) {
        const std::lock_guard guard{mutex};
        seen.push_back(event);
    });

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while ((*server)->connections() == 0U && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    }
    const auto sink = (*server)->sink();
    sink(
        protocol::Event{.name = "playback.changed", .data = protocol::Json{{"status", "playing"}}});

    bool arrived = false;
    while (!arrived && std::chrono::steady_clock::now() < deadline) {
        {
            const std::lock_guard guard{mutex};
            arrived = !seen.empty();
        }
        if (!arrived) {
            std::this_thread::sleep_for(std::chrono::milliseconds{2});
        }
    }
    require(arrived, "an unsolicited event reaches the client");
    const std::lock_guard guard{mutex};
    require(seen.front().name == "playback.changed", "with its name");
    require(seen.front().data.at("status") == "playing", "and its data");

    (*server)->stop();
}

// A quick job -- a preflight -- can finish before job.submit's answer is
// back: its job.finished arrives while nobody waits on it yet. run_job still
// gets its outcome, rather than waiting for ever.
void a_job_done_before_its_submission_answers_is_not_lost(const std::filesystem::path& path) {
    protocol::Dispatcher dispatcher;
    std::shared_ptr<engine::EventSink> sink = std::make_shared<engine::EventSink>();
    dispatcher.on("job.submit", [sink](const protocol::Json&) -> core::Result<protocol::Json> {
        (*sink)(protocol::Event{
            .name = "job.finished",
            .data = protocol::Json{{"job_id", "j1"}, {"outcome", {{"done", true}}}}});
        // The event well on its way before the answer.
        std::this_thread::sleep_for(std::chrono::milliseconds{50});
        return protocol::Json{{"job_id", "j1"}};
    });
    auto server = engine::Server::listen(path, dispatcher);
    require(server.has_value(), "the engine binds");
    *sink = (*server)->sink();
    (*server)->start();

    auto client = protocol::Client::connect(path);
    require(client.has_value(), "the client connects");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while ((*server)->connections() == 0U && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    }
    auto ran = std::async(std::launch::async, [&client] {
        return (*client)->run_job("quick", protocol::Json::object(), {}, {});
    });
    require(ran.wait_for(std::chrono::seconds{5}) == std::future_status::ready,
            "a job finished before its submission answered is not waited on for ever");
    const auto outcome = ran.get();
    require(outcome.has_value() && outcome->value("done", false),
            "and its outcome is the one the engine said");

    (*server)->stop();
}

void a_vanished_engine_fails_rather_than_hangs(const std::filesystem::path& path) {
    // Unanswered until the test lets it go: stopping the server waits for
    // its handlers, so a handler that only slept would hold the stop as long.
    std::promise<void> release;
    const auto released = release.get_future().share();
    protocol::Dispatcher dispatcher;
    dispatcher.on("never", [released](const protocol::Json&) -> core::Result<protocol::Json> {
        released.wait_for(std::chrono::seconds{30});
        return protocol::Json{};
    });

    auto server = engine::Server::listen(path, dispatcher);
    require(server.has_value(), "the engine binds");
    (*server)->start();

    auto client = protocol::Client::connect(path);
    require(client.has_value(), "the client connects");

    // A call that outlives the engine's patience is an error, never a wedged
    // thread: a UI calling this must stay answerable.
    const auto started = std::chrono::steady_clock::now();
    const auto timed_out =
        (*client)->call("never", protocol::Json::object(), std::chrono::milliseconds{100});
    const auto waited = std::chrono::steady_clock::now() - started;
    require(!timed_out, "a call that is not answered fails");
    require(timed_out.error().code == core::ErrorCode::io, "as a transport failure");
    require(waited < std::chrono::seconds{5}, "and returns promptly rather than hanging");

    // An engine that goes away mid-call is reported too, rather than leaving
    // the caller waiting for a socket that will never speak again.
    release.set_value();
    (*server)->stop();
    const auto after =
        (*client)->call("never", protocol::Json::object(), std::chrono::milliseconds{500});
    require(!after, "calling a stopped engine fails");
}

// ADR-0362: what the Studio saw. The engine's host forgot the connection, the
// client's socket still said it was open, and the window showed the track that
// was playing when it went quiet -- for hours, because nothing ever tried the
// connection again. A peer that neither answers nor hangs up must still end
// the connection, as a peer that hangs up does.
void a_connection_that_stops_answering_is_ended() {
    std::array<int, 2> pair{-1, -1};
    require(core::socketpair_cloexec(AF_UNIX, SOCK_STREAM, 0, pair.data()) == 0,
            "a socket pair opens");
    // pair[1] is the forgotten end: kept open, never read from or answered.
    std::promise<void> closed;
    auto ended = closed.get_future();
    auto client = protocol::Client::adopt(
        pair[0], protocol::Client::Liveness{.idle = std::chrono::milliseconds{100},
                                            .patience = std::chrono::milliseconds{200}});
    std::atomic_bool told{false};
    client->on_closed([&] {
        if (!told.exchange(true)) {
            closed.set_value();
        }
    });
    require(client->connected(), "the connection starts open");
    require(ended.wait_for(std::chrono::seconds{5}) == std::future_status::ready,
            "a silent peer ends the connection rather than leaving it open for ever");
    require(!client->connected(), "and the client says it is no longer connected");

    // It was asked, rather than given up on unasked.
    pollfd readable{.fd = pair[1], .events = POLLIN, .revents = 0};
    require(::poll(&readable, 1, 0) > 0, "the client asked the peer something first");
    std::array<char, 256> asked{};
    const auto got = ::recv(pair[1], asked.data(), asked.size() - 1U, 0);
    require(got > 0 && std::string_view{asked.data(), static_cast<std::size_t>(got)}.find(
                           "session.ping") != std::string_view::npos,
            "and what it asked was session.ping");

    const auto failed =
        client->call("anything", protocol::Json::object(), std::chrono::milliseconds{500});
    require(!failed, "and a call on it fails at once rather than waiting");
    client.reset();
    ::close(pair[1]);
}

// The other half: an engine busy with a slow request is not dead. The ping is
// answered ahead of the queue, so a request that takes longer than the whole
// patience does not cost the connection.
void a_busy_engine_is_not_mistaken_for_a_dead_one(const std::filesystem::path& path) {
    protocol::Dispatcher dispatcher;
    dispatcher.on("slow", [](const protocol::Json&) -> core::Result<protocol::Json> {
        std::this_thread::sleep_for(std::chrono::milliseconds{900});
        return protocol::Json{{"slow", true}};
    });
    auto server = engine::Server::listen(path, dispatcher);
    require(server.has_value(), "the engine binds");
    (*server)->start();

    auto descriptor = protocol::open_connection(
        protocol::Endpoint{.socket = path, .host = {}, .port = 0, .token = {}});
    require(descriptor.has_value(), "the connection opens");
    auto client = protocol::Client::adopt(
        *descriptor, protocol::Client::Liveness{.idle = std::chrono::milliseconds{50},
                                                .patience = std::chrono::milliseconds{300}});
    std::atomic_bool dropped{false};
    client->on_closed([&] { dropped.store(true); });

    const auto slow = client->call("slow");
    require(slow.has_value(), "a request slower than the patience is still answered");
    require(client->connected() && !dropped.load(), "and the connection is kept");

    // Idle well past several pings: each is answered, none ends it.
    std::this_thread::sleep_for(std::chrono::milliseconds{400});
    require(client->connected() && !dropped.load(), "an idle engine that answers is kept");

    (*server)->stop();
}

} // namespace

int main() {
    const auto directory = std::filesystem::temp_directory_path() /
                           ("trackknife-roundtrip-" + core::StableId::random().to_string());
    std::filesystem::create_directory(directory);
    calls_and_errors_survive_the_round_trip(directory / "a.sock");
    events_reach_the_client(directory / "b.sock");
    a_vanished_engine_fails_rather_than_hangs(directory / "c.sock");
    a_job_done_before_its_submission_answers_is_not_lost(directory / "d.sock");
    a_connection_that_stops_answering_is_ended();
    a_busy_engine_is_not_mistaken_for_a_dead_one(directory / "e.sock");
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    std::cout << "protocol round trip: 6 scenarios\n";
    return EXIT_SUCCESS;
}
