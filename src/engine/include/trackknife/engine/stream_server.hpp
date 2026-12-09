// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/result.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace trackknife::engine {

// The files an output agent without its own copy of the music
// fetches, over plain HTTP so the agent's decoder can read, and seek in, them
// as it reads any URL.
//
//   GET /stream?path=<encoded raw path>&token=<stream token>[&format=opus&bitrate=N]
//
// and takes the files another engine sends (Receptions):
//
//   PUT /receive?id=<id>
//
// This is the HTTP side only. What a request gets -- whether its token or
// ticket opens anything, and which file answers it, a converted one
// included -- is `resolve`'s to say (MediaStreams). Ranges are honoured;
// every response closes its connection.
class StreamServer final {
  public:
    // The file to send for a query string; an error says why not, as a
    // status: unauthorized is 403, not_found 404, a bad request 400.
    using Resolve = std::function<core::Result<std::string>(std::string_view query)>;
    // A protocol connection for a WebSocket asked at /protocol --
    // a descriptor whose lines are the engine's protocol, needing the
    // password as one on TCP does; -1 when there is none to give.
    using Connect = std::function<int()>;
    // A request's body: up to `most` bytes into `into`, how many were read,
    // 0 at its end and below 0 when the connection failed.
    using Body = std::function<std::int64_t(char* into, std::size_t most)>;
    // What a PUT to /receive brings, for its query string; an error says
    // why it was not taken, as a status like Resolve's.
    using Receive = std::function<core::Result<void>(std::string_view query, std::int64_t length,
                                                     const Body& body)>;

    // Port 0 asks for an ephemeral port, which `port()` then reports.
    [[nodiscard]] static core::Result<std::unique_ptr<StreamServer>>
    listen(const std::string& host, std::uint16_t port, Resolve resolve, Connect connect = {});

    StreamServer(const StreamServer&) = delete;
    StreamServer(StreamServer&&) = delete;
    StreamServer& operator=(const StreamServer&) = delete;
    StreamServer& operator=(StreamServer&&) = delete;
    ~StreamServer();

    // Before start(): files sent here are taken by `receive`. Without it,
    // a PUT is not allowed.
    void on_receive(Receive receive);
    void start();
    // Stops accepting, cuts every transfer short and joins. Safe to call twice.
    void stop();

    [[nodiscard]] std::uint16_t port() const noexcept { return port_; }

  private:
    struct Transfer;

    StreamServer(int listener, int wakeup_read, int wakeup_write, std::uint16_t port,
                 Resolve resolve, Connect connect);
    void accept_loop();
    void serve(const std::shared_ptr<Transfer>& transfer);
    void reap();
    void take(int descriptor, std::string_view head, std::string_view target);

    int listener_;
    int wakeup_read_;
    int wakeup_write_;
    std::uint16_t port_;
    const Resolve resolve_;
    const Connect connect_;
    Receive receive_;
    std::atomic<bool> running_{false};
    std::thread acceptor_;
    std::mutex mutex_;
    std::vector<std::shared_ptr<Transfer>> transfers_;
};

} // namespace trackknife::engine
