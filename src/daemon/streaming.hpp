// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/engine/media_streams.hpp"
#include "trackknife/engine/outputs.hpp"
#include "trackknife/engine/receptions.hpp"
#include "trackknife/engine/stream_server.hpp"

#include <memory>

namespace trackknife::engine {
class Server;
}

namespace trackknife::daemon {

struct Settings;

// All bound before clients arrive. The server and the outputs using its
// URLs must go away before the cache and the files being received.
struct Streaming {
    explicit Streaming(engine::Catalogue& source) : catalogue(source), receptions(source) {}

    bool bind(Settings& settings, bool listen_by_default, engine::Server* tcp_server,
              protocol::Dispatcher& dispatcher, engine::Player& player);
    bool configure(engine::Outputs& outputs);
    void start();
    void stop_discovery();

#if MELODY_ENABLE_UPNP
    std::shared_ptr<discovery::UpnpDiscovery> upnp;
    engine::Outputs* upnp_outputs{nullptr};
    core::Result<output::RendererTrack> prepare(const output::StreamRequest& request,
                                                const discovery::UpnpRenderer& renderer);
#endif
    std::unique_ptr<engine::TranscodeCache> transcodes;
    std::unique_ptr<engine::MediaStreams> media;
    engine::Catalogue& catalogue;
    engine::Receptions receptions;
    std::unique_ptr<engine::StreamServer> streams;
    output::AgentPaths agent_paths;
};

} // namespace trackknife::daemon
