// SPDX-License-Identifier: GPL-3.0-only

#include "streaming.hpp"
#include "settings.hpp"

#include "trackknife/core/posix.hpp"
#include "trackknife/core/stable_id.hpp"
#include "trackknife/engine/server.hpp"
#include "trackknife/engine/token.hpp"
#include "trackknife/formats/probe.hpp"
#include "trackknife/protocol/client.hpp"

#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <utility>

namespace trackknife::daemon {

bool Streaming::bind(Settings& settings, const bool listen_by_default, engine::Server* tcp_server,
                     protocol::Dispatcher& dispatcher, engine::Player& player) {
    auto& http_address = settings.http_address;
#if MELODY_ENABLE_UPNP
    // Discovery starts before the streams, for its address: an
    // engine kept to this machine serves its renderers there only, not on
    // every network it is on. Renderers reach the outputs once it begins.
    if (settings.upnp_enabled) {
        auto found = discovery::UpnpDiscovery::start(
            [this](const auto& renderer) {
                if (upnp_outputs != nullptr) {
                    upnp_outputs->renderer_changed(renderer);
                }
            },
            settings.upnp_interface);
        if (!found) {
            std::cerr << found.error().message << "\n";
            return false;
        }
        upnp = std::move(*found);
        if (const auto endpoint = protocol::Endpoint::parse(http_address, {});
            settings.local_only && endpoint && endpoint->tcp() &&
            (endpoint->host == "0.0.0.0" || endpoint->host == "::" || endpoint->host.empty()) &&
            !upnp->address().empty()) {
            http_address = upnp->address() + ":" + std::to_string(endpoint->port);
        }
    }
#endif
    if (http_address.empty()) {
        return true;
    }
    const auto endpoint = protocol::Endpoint::parse(http_address, {});
    auto token = engine::random_token();
    if (!endpoint || !endpoint->tcp() || !token) {
        std::cerr << "melodyd: --http wants HOST:PORT, got " << http_address << "\n";
        return false;
    }
    transcodes = std::make_unique<engine::TranscodeCache>(
        settings.state_directory / "transcodes", settings.transcode_cache_mb * 1024U * 1024U);
    media = std::make_unique<engine::MediaStreams>(
        *token, [&player](const std::string& raw_path) { return player.holds(raw_path); },
        transcodes.get());
    // The protocol as a WebSocket at /protocol, for clients
    // behind an HTTP proxy -- a connection to the TCP listener, asking
    // its password; none without one, as TCP needs one.
    engine::StreamServer::Connect connect;
    if (tcp_server) {
        connect = [tcp_server]() -> int {
            std::array<int, 2> pair{-1, -1};
            if (core::socketpair_cloexec(AF_UNIX, SOCK_STREAM, 0, pair.data()) < 0) {
                return -1;
            }
            tcp_server->attach(pair[0], false);
            return pair[1];
        };
    }
    auto listening = engine::StreamServer::listen(
        endpoint->host, endpoint->port,
        [this](const std::string_view query) { return media->resolve(query); }, std::move(connect));
    if (!listening && listen_by_default) {
        std::cerr << "melodyd: " << http_address << " is taken (" << listening.error().message
                  << "); output agents cannot be streamed to\n";
        return true;
    }
    if (!listening) {
        std::cerr << "melodyd: could not serve streams on " << http_address << ": "
                  << listening.error().message << "\n";
        return false;
    }
    streams = std::move(*listening);
    agent_paths.stream_port = streams->port();
    engine::register_stream_methods(dispatcher, *media, catalogue, streams->port());
    streams->on_receive([this](const std::string_view query, const std::int64_t length,
                               const engine::StreamServer::Body& body) {
        return receptions.write(query, length, body);
    });
    engine::register_reception_methods(dispatcher, receptions, streams->port());
    agent_paths.stream_token = std::move(*token);
    // Served on every address, each agent fetches from the one it
    // reached the engine at; on one address, from that one.
    if (endpoint->host != "0.0.0.0" && endpoint->host != "::" && !endpoint->host.empty()) {
        agent_paths.stream_host = endpoint->host;
    }
    std::cerr << "melodyd: serving streams to agents on " << endpoint->describe() << "\n";
    return true;
}

bool Streaming::configure(engine::Outputs& outputs) {
#if MELODY_ENABLE_UPNP
    if (upnp) {
        if (!streams) {
            std::cerr << "melodyd: --upnp needs --http bound to a LAN address\n";
            return false;
        }
        upnp_outputs = &outputs;
        outputs.configure_upnp(upnp, [this](const auto& request, const auto& renderer) {
            return prepare(request, renderer);
        });
    }
#else
    static_cast<void>(outputs);
#endif
    return true;
}

void Streaming::start() {
    if (streams) {
        streams->start();
    }
#if MELODY_ENABLE_UPNP
    if (upnp) {
        upnp->begin();
    }
#endif
}

void Streaming::stop_discovery() {
#if MELODY_ENABLE_UPNP
    if (upnp) {
        upnp->stop();
    }
#endif
}

#if MELODY_ENABLE_UPNP
core::Result<output::RendererTrack> Streaming::prepare(const output::StreamRequest& request,
                                                       const discovery::UpnpRenderer& renderer) {
    if (renderer.address.empty() || renderer.address.starts_with("127.")) {
        return core::fail(core::ErrorCode::unsupported, "renderer has no reachable engine address");
    }
    auto probe = formats::probe_local_media(request.raw_path);
    if (!probe) {
        return std::unexpected(probe.error());
    }
    std::int64_t duration = probe->duration_ms.value_or(0);
    auto mime = output::stream_content_type(request.raw_path);
    int source_sample_rate = 0;
    const auto selected_stream =
        request.selection.stream_index ? request.selection.stream_index : probe->best_audio_stream;
    if (selected_stream && *selected_stream >= 0) {
        const auto chosen = std::ranges::find(probe->audio_streams, *selected_stream,
                                              &formats::AudioStreamInfo::stream_index);
        if (chosen != probe->audio_streams.end()) {
            source_sample_rate = chosen->sample_rate;
        }
    }
    const auto delivery =
        output::renderer_compatible_request(request, renderer, source_sample_rate);
    if (delivery.format) {
        auto converted = transcodes->ensure(engine::TranscodeSource{.raw_path = delivery.raw_path,
                                                                    .selection = delivery.selection,
                                                                    .segment = delivery.segment},
                                            *delivery.format);
        if (!converted) {
            return std::unexpected(converted.error());
        }
        mime = output::stream_content_type(converted->native());
        if (auto converted_probe = formats::probe_local_media(converted->native())) {
            duration = converted_probe->duration_ms.value_or(duration);
        }
    }
    const auto base =
        "http://" + renderer.address + ":" + std::to_string(streams->port()) + "/stream?";
    // Long enough to play the track and pause a while; the output
    // prepares it again before a resume or seek past this.
    const auto lifetime = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::hours{6} + std::chrono::milliseconds{std::max<std::int64_t>(0, duration)});
    const auto expires = std::chrono::system_clock::now() + lifetime;
    // Distinct URLs also distinguish two consecutive occurrences of the same song.
    const auto url = base + media->ticket(delivery, lifetime) +
                     "&occurrence=" + core::StableId::random().to_string();
    std::string title = std::filesystem::path{request.raw_path}.stem().string(), artist, album,
                artwork;
    for (const auto& tag : probe->tags) {
        auto name = tag.name;
        std::ranges::transform(name, name.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (name == "title") {
            title = tag.value;
        }
        if (name == "artist") {
            artist = tag.value;
        }
        if (name == "album") {
            album = tag.value;
        }
    }
    if (transcodes->artwork(request.raw_path)) {
        output::StreamRequest cover{.raw_path = request.raw_path,
                                    .format = {},
                                    .selection = {},
                                    .segment = {},
                                    .artwork = true};
        artwork = base + media->ticket(cover, lifetime);
    }
    return output::RendererTrack{
        .source = request,
        .url = url,
        .metadata = output::renderer_didl(url, mime, duration, title, artist, album, artwork),
        .duration_ms = duration,
        .expires = expires};
}
#endif

} // namespace trackknife::daemon
