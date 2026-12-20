// SPDX-License-Identifier: GPL-3.0-only
#include "test_checks.hpp"
#include "trackknife/discovery/upnp.hpp"
#include "trackknife/output/upnp_audition.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <thread>

using namespace trackknife;
namespace {
using checks::require;

class Renderer final : public discovery::UpnpControl {
  public:
    std::string state{"STOPPED"}, uri, next, position{"0:00:00"};
    std::string sink{"http-get:*:audio/flac:*,http-get:*:audio/wav:*"};
    bool reject_next{false}, reject_seek_while_stopped{false}, ignore_play{false}, fail{false};
    bool ignore_stop{false};
    unsigned stuck_loads{0}, readiness_polls{0}, pending_polls{0}, reject_play{0};
    int volume{100};
    std::vector<std::string> actions;
    discovery::UpnpValues report;
    // A slow speaker: each action takes this long, as a real one on a busy
    // network does.
    std::chrono::milliseconds delay{0};
    std::mutex mutex;
    core::Result<discovery::UpnpValues> action(const discovery::UpnpService&,
                                               const std::string& name,
                                               const discovery::UpnpValues& args) override {
        std::this_thread::sleep_for(delay);
        const std::lock_guard guard{mutex};
        actions.push_back(name);
        if (fail) {
            return std::unexpected(
                core::Error{.code = core::ErrorCode::io, .message = "disconnected", .context = {}});
        }
        if (name == "GetProtocolInfo") {
            return discovery::UpnpValues{{"Sink", sink}};
        }
        require(args.at("InstanceID") == "0", "transport addresses instance zero");
        if (name == "SetAVTransportURI") {
            uri = args.at("CurrentURI");
            state = "STOPPED";
            if (uri.empty()) {
                state = "NO_MEDIA_PRESENT";
                pending_polls = 0;
            } else if (stuck_loads > 0) {
                --stuck_loads;
                state = "TRANSITIONING";
                pending_polls = 0;
            } else if (readiness_polls > 0) {
                state = "TRANSITIONING";
                pending_polls = readiness_polls;
            }
        }
        if (name == "SetNextAVTransportURI") {
            if (reject_next) {
                return std::unexpected(core::Error{
                    .code = core::ErrorCode::unsupported, .message = "401", .context = {}});
            }
            next = args.at("NextURI");
        }
        if (name == "Play") {
            require(state != "TRANSITIONING", "never send Play before transport readiness");
            if (reject_play > 0) {
                --reject_play;
                state = "TRANSITIONING";
                pending_polls = 2;
                return std::unexpected(core::Error{.code = core::ErrorCode::io,
                                                   .message = "Transition not available",
                                                   .context = {{.key = "upnp", .value = "701"}}});
            }
            if (!ignore_play) {
                state = "PLAYING";
            }
        }
        if (name == "Pause") {
            state = "PAUSED_PLAYBACK";
        }
        if (name == "Stop" && !ignore_stop) {
            state = "STOPPED";
        }
        if (name == "Seek") {
            if (reject_seek_while_stopped && state != "PLAYING") {
                return std::unexpected(core::Error{.code = core::ErrorCode::unsupported,
                                                   .message = "seek needs PLAYING",
                                                   .context = {}});
            }
            position = args.at("Target");
        }
        if (name == "SetVolume") {
            volume = std::stoi(args.at("DesiredVolume"));
        }
        if (name == "GetTransportInfo") {
            if (pending_polls > 0 && --pending_polls == 0) {
                state = "STOPPED";
            }
            return discovery::UpnpValues{{"CurrentTransportState", state}};
        }
        if (name == "GetPositionInfo") {
            return discovery::UpnpValues{
                {"TrackURI", uri}, {"RelTime", position}, {"TrackDuration", "0:03:00"}};
        }
        return discovery::UpnpValues{};
    }
    discovery::UpnpValues take_events(const std::string&) override {
        const std::lock_guard guard{mutex};
        auto event = std::move(report);
        report.clear();
        return event;
    }
};
void kef_recovery_tests(discovery::UpnpRenderer device) {
    device.manufacturer = "KEF";
    device.model = "LS50 Wireless II";
    const auto count = [](const Renderer& renderer, const std::string& name) {
        return std::count(renderer.actions.begin(), renderer.actions.end(), name);
    };
    const auto make = [&device](const std::shared_ptr<Renderer>& renderer,
                                std::chrono::steady_clock::time_point& now, unsigned& tickets) {
        auto output = std::make_unique<output::UpnpAudition>(
            device.udn, renderer,
            [&tickets](const output::StreamRequest& source,
                       const discovery::UpnpRenderer&) -> core::Result<output::RendererTrack> {
                return output::RendererTrack{.source = source,
                                             .url = "http://engine/stream?ticket=" +
                                                    std::to_string(++tickets),
                                             .metadata = "didl",
                                             .duration_ms = 180000,
                                             .expires = {}};
            },
            false, [&now] { return now; });
        output->update(device);
        return output;
    };
    {
        auto renderer = std::make_shared<Renderer>();
        renderer->readiness_polls = 2;
        auto now = std::chrono::steady_clock::time_point{};
        unsigned tickets = 0;
        auto output = make(renderer, now, tickets);
        require(output->load_and_play({.raw_path = "/track.flac"}, {}).has_value(), "KEF load");
        require(count(*renderer, "SetAVTransportURI") == 0, "Stop is confirmed before URI load");
        output->poll();
        require(count(*renderer, "Play") == 0, "URI readiness is confirmed before Play");
        output->poll();
        require(count(*renderer, "Play") == 0, "KEF loading may take several polls");
        output->poll();
        output->poll();
        require(output->snapshot().state == audio::LocalAuditionState::playing, "KEF starts");
        require(!output->queue_gapless_next({.raw_path = "/next.flac"}, {}, 42),
                "KEF declines gapless so the engine uses its normal queue progression");
        require(output->clear_gapless_next().has_value(), "KEF clear is local");
        output->update(device); // SSDP refresh must not restore gapless.
        require(!output->queue_gapless_next({.raw_path = "/next.flac"}, {}, 42),
                "KEF rediscovery keeps compatibility mode");
        require(count(*renderer, "SetNextAVTransportURI") == 0,
                "KEF is never sent SetNext, including an empty URI");
        require(output->seek_to_seconds(30).has_value(), "KEF seek while playing");
        output->poll();
        renderer->position = "0:00:31";
        output->poll();
        require(output->snapshot().position_sample == 31000,
                "a seek's new generation still follows playback position");
        renderer->state = "TRANSITIONING";
        renderer->position = "0:00:00";
        output->poll();
        require(output->snapshot().position_sample == 31000,
                "a transition's zero position does not erase the recovery point");
        renderer->state = "PLAYING";
        renderer->position = "0:00:32";
        output->poll();
        renderer->state = "STOPPED";
        output->poll();
        require(output->snapshot().state == audio::LocalAuditionState::ended,
                "KEF normal completion still advances through the engine");
    }
    {
        auto renderer = std::make_shared<Renderer>();
        renderer->reject_play = 1;
        auto now = std::chrono::steady_clock::time_point{};
        unsigned tickets = 0;
        auto output = make(renderer, now, tickets);
        require(output->load_and_play({.raw_path = "/race.flac"}, {}).has_value(),
                "KEF readiness race");
        output->poll();
        output->poll(); // Reports STOPPED but Play races a transition (701).
        output->poll();
        require(count(*renderer, "Play") == 1 && output->wants_playing(),
                "701 waits for readiness instead of retrying immediately or pausing");
        output->poll();
        output->poll();
        require(count(*renderer, "Play") == 2 &&
                    output->snapshot().state == audio::LocalAuditionState::playing,
                "Play is retried after the renderer becomes ready");
    }
    {
        auto renderer = std::make_shared<Renderer>();
        renderer->stuck_loads = 1;
        renderer->reject_seek_while_stopped = true;
        auto now = std::chrono::steady_clock::time_point{};
        unsigned tickets = 0;
        auto output = make(renderer, now, tickets);
        require(output->restore_paused({.raw_path = "/track.flac"}, {}, 42000, {}).has_value(),
                "KEF restore keeps position without sending a URI");
        require(output->play().has_value(), "KEF resume starts a bounded attempt");
        const auto instance = output->snapshot().playback_instance;
        output->poll(); // Set original URI; it stays TRANSITIONING.
        now += std::chrono::seconds{19};
        output->poll();
        require(tickets == 1, "no premature recovery");
        now += std::chrono::seconds{1};
        output->poll(); // Prepare fresh ticket and Stop.
        require(tickets == 2 && count(*renderer, "Stop") == 2, "one recovery begins at 20 seconds");
        output->poll(); // Confirm Stop and clear the URI.
        require(renderer->uri.empty(), "clear only after Stop was confirmed");
        output->poll(); // Confirm clear and load the fresh URI.
        output->poll(); // Confirm load and Play, then restore the seek.
        output->poll();
        require(renderer->uri == "http://engine/stream?ticket=2" && renderer->position == "0:00:42",
                "fresh ticket and saved position recovered");
        require(output->snapshot().state == audio::LocalAuditionState::playing &&
                    output->snapshot().raw_path == "/track.flac" &&
                    output->snapshot().position_sample == 42000 &&
                    output->snapshot().playback_instance == instance &&
                    output->snapshot().chain_transitions == 0,
                "recovery does not manufacture another occurrence or end-of-track");
        renderer->position = "0:00:43";
        output->poll();
        now += std::chrono::seconds{40};
        output->poll();
        require(tickets == 2, "progress cancels the startup watchdog");
        renderer->uri = "http://another-controller/music";
        renderer->state = "TRANSITIONING";
        now += std::chrono::seconds{40};
        output->poll();
        require(!output->wants_playing() && tickets == 2 && count(*renderer, "Stop") == 2,
                "another controller is never stopped by automatic recovery");
    }
    {
        auto renderer = std::make_shared<Renderer>();
        renderer->state = "TRANSITIONING";
        renderer->ignore_stop = true;
        auto now = std::chrono::steady_clock::time_point{};
        unsigned tickets = 0;
        auto output = make(renderer, now, tickets);
        require(output->load_and_play({.raw_path = "/track.flac"}, {}).has_value(),
                "wedged KEF load");
        now += std::chrono::seconds{20};
        output->poll();
        now += std::chrono::seconds{20};
        output->poll();
        require(output->snapshot().state == audio::LocalAuditionState::paused &&
                    output->snapshot().error && !output->wants_playing(),
                "a fully wedged KEF ends with a visible error, not infinite buffering");
        for (int i = 0; i < 10; ++i) {
            now += std::chrono::seconds{20};
            output->poll();
        }
        require(count(*renderer, "Stop") == 2 && count(*renderer, "Play") == 0 && tickets == 2 &&
                    output->snapshot().state == audio::LocalAuditionState::paused &&
                    output->snapshot().error,
                "failed recovery never retries forever or clears its error");
    }
    {
        auto renderer = std::make_shared<Renderer>();
        renderer->stuck_loads = 1;
        auto now = std::chrono::steady_clock::time_point{};
        unsigned tickets = 0;
        auto output = make(renderer, now, tickets);
        require(output->load_and_play({.raw_path = "/old.flac"}, {}).has_value(), "load to cancel");
        require(output->pause().has_value(), "pause while waiting for Stop");
        now += std::chrono::seconds{50};
        output->poll();
        require(tickets == 1 && count(*renderer, "Play") == 0, "pause cancels pending recovery");
        require(output->play().has_value(), "resume the pending source");
        output->poll();
        require(output->load_and_play({.raw_path = "/new.flac"}, {}).has_value(),
                "replace a stalled track");
        output->poll();
        output->poll();
        output->poll();
        require(output->snapshot().state == audio::LocalAuditionState::playing &&
                    output->snapshot().raw_path == "/new.flac",
                "new track supersedes old recovery");
    }
    // A KEF paused on the track resumes where it is. Reloading it
    // played the song's first seconds before the seek took.
    const auto paused_kef = [&make](const std::shared_ptr<Renderer>& renderer,
                                    std::chrono::steady_clock::time_point& now, unsigned& tickets) {
        auto output = make(renderer, now, tickets);
        require(output->load_and_play({.raw_path = "/long.flac"}, {}).has_value(), "KEF load");
        output->poll(); // Stop confirmed: the URI is set.
        output->poll(); // URI confirmed: Play.
        output->poll(); // PLAYING.
        require(output->snapshot().state == audio::LocalAuditionState::playing, "KEF plays");
        renderer->position = "0:01:32";
        output->poll();
        require(output->pause().has_value(), "KEF pause");
        output->poll();
        require(renderer->state == "PAUSED_PLAYBACK" && output->snapshot().position_sample == 92000,
                "paused at 1:32");
        renderer->actions.clear();
        return output;
    };
    {
        auto renderer = std::make_shared<Renderer>();
        auto now = std::chrono::steady_clock::time_point{};
        unsigned tickets = 0;
        auto output = paused_kef(renderer, now, tickets);
        require(output->play().has_value(), "KEF resume");
        require(count(*renderer, "Play") == 1 && count(*renderer, "Stop") == 0 &&
                    count(*renderer, "SetAVTransportURI") == 0 && count(*renderer, "Seek") == 0,
                "a paused KEF is sent Play, not stopped, reloaded and sought");
        renderer->position = "0:01:33";
        output->poll();
        require(output->snapshot().state == audio::LocalAuditionState::playing &&
                    output->snapshot().position_sample == 93000 && tickets == 1,
                "it plays on from where it was paused");
        now += std::chrono::seconds{60};
        output->poll();
        require(count(*renderer, "Stop") == 0, "progress ends the resume's watchdog");
    }
    {
        auto renderer = std::make_shared<Renderer>();
        auto now = std::chrono::steady_clock::time_point{};
        unsigned tickets = 0;
        auto output = paused_kef(renderer, now, tickets);
        renderer->state = "STOPPED"; // As after the speaker's own standby.
        require(output->play().has_value(), "resume a KEF that let go of the track");
        require(count(*renderer, "Stop") == 1 && count(*renderer, "Play") == 0,
                "one no longer paused on the track is reloaded, as before");
        renderer->position = "0:00:00"; // A reloaded track starts at its beginning.
        output->poll();
        output->poll();
        output->poll();
        require(renderer->position == "0:01:32" && count(*renderer, "Seek") == 1 && tickets == 2 &&
                    output->snapshot().state == audio::LocalAuditionState::playing,
                "the reload restores the paused position");
    }
    {
        auto renderer = std::make_shared<Renderer>();
        auto now = std::chrono::steady_clock::time_point{};
        unsigned tickets = 0;
        auto output = paused_kef(renderer, now, tickets);
        renderer->ignore_play = true; // Acknowledged, and nothing happens.
        require(output->play().has_value(), "resume that does not take");
        output->poll();
        now += std::chrono::seconds{4};
        output->poll();
        require(count(*renderer, "Stop") == 0, "a slow start is given its five seconds");
        now += std::chrono::seconds{1};
        renderer->ignore_play = false;
        output->poll(); // Fresh ticket and Stop: the one recovery.
        require(count(*renderer, "Stop") == 1 && tickets == 2,
                "a resume that did not take is reloaded after five seconds");
        renderer->position = "0:00:00";
        output->poll();
        output->poll();
        output->poll();
        output->poll();
        require(renderer->uri == "http://engine/stream?ticket=2" &&
                    renderer->position == "0:01:32" && count(*renderer, "Seek") == 1 &&
                    output->snapshot().state == audio::LocalAuditionState::playing,
                "and plays from the paused position");
    }
    {
        auto renderer = std::make_shared<Renderer>();
        auto now = std::chrono::steady_clock::time_point{};
        unsigned tickets = 0;
        auto output = paused_kef(renderer, now, tickets);
        renderer->reject_play = 1; // 701, and TRANSITIONING for two polls.
        require(output->play().has_value(), "resume refused mid-transition");
        require(count(*renderer, "Play") == 1 && count(*renderer, "Stop") == 1,
                "a refused resume reloads at once");
        renderer->position = "0:00:00";
        for (int i = 0; i < 6; ++i) {
            output->poll();
        }
        require(renderer->position == "0:01:32" && count(*renderer, "Seek") == 1 &&
                    output->snapshot().state == audio::LocalAuditionState::playing,
                "and still plays from the paused position");
    }
}
} // namespace
int main() {
    const std::string description = R"(<root xmlns="urn:schemas-upnp-org:device-1-0"><device>
      <deviceType>urn:schemas-upnp-org:device:MediaRenderer:2</deviceType><UDN>uuid:speaker</UDN>
      <friendlyName>Kitchen &amp; dining</friendlyName><manufacturer>Sonos, Inc.</manufacturer>
      <modelName>Era 100</modelName><serviceList>
      <service><serviceType>urn:schemas-upnp-org:service:AVTransport:2</serviceType>
      <controlURL>/av/control</controlURL><eventSubURL>events</eventSubURL></service>
      <service><serviceType>urn:schemas-upnp-org:service:ConnectionManager:1</serviceType>
      <controlURL>/connection</controlURL></service></serviceList></device></root>)";
    auto parsed =
        discovery::parse_upnp_renderer(description, "http://192.0.2.2/device.xml", "192.0.2.1");
    require(parsed && parsed->udn == "uuid:speaker" && parsed->name == "Kitchen & dining",
            "description preserves UDN and decodes XML");
    {
        // A container bridge listed before the LAN, as on a NAS running
        // Docker: discovery takes the interface the default route leaves by.
        const std::vector<discovery::NetworkInterface> interfaces{
            {.name = "lo", .address = 0x7f000001U, .usable = false},
            {.name = "br-449dc1b8745a", .address = 0xac120001U, .usable = true},
            {.name = "docker0", .address = 0xac110001U, .usable = false},
            {.name = "enp0s13f0u1", .address = 0xc0a800c8U, .usable = true},
        };
        require(discovery::choose_upnp_interface(interfaces, 0xc0a800c8U) == "enp0s13f0u1",
                "the default route's interface is chosen over a bridge listed first");
        require(discovery::choose_upnp_interface(interfaces, std::nullopt) == "br-449dc1b8745a",
                "without a route, the first usable interface");
        require(discovery::choose_upnp_interface(
                    {{.name = "en0", .address = 0xa9fe0102U, .usable = true},
                     {.name = "en1", .address = 0xc0a80105U, .usable = true}},
                    std::nullopt) == "en1",
                "a link-local address is not a network");
        require(discovery::choose_upnp_interface({}, 0xc0a800c8U).empty(),
                "no interface, none chosen");
    }
    require(discovery::upnp_xml_escape("A\x01"
                                       "B\tC<") == "AB\tC&lt;",
            "control characters XML cannot carry are left out");
    require(parsed->manufacturer == "Sonos, Inc." && parsed->model == "Era 100",
            "description keeps renderer identity needed for compatibility limits");
    kef_recovery_tests(*parsed);
    require(parsed->transport.control_url == "http://192.0.2.2/av/control" &&
                parsed->transport.event_url == "http://192.0.2.2/events",
            "service URLs resolve against description location");
    require(!discovery::parse_upnp_renderer("<!DOCTYPE x><root/>", "http://host/a", "host"),
            "reject document types");
    require(!discovery::parse_upnp_renderer("<root/>", "http://host/a", "host"),
            "missing services rejected");
    const auto change = discovery::parse_upnp_last_change(
        R"(<Event><InstanceID val="3"><TransportState val="STOPPED"/></InstanceID><InstanceID val="0"><TransportState val="PLAYING"/><Volume channel="Master" val="32"/><Volume channel="LF" val="99"/></InstanceID></Event>)");
    require(change.at("TransportState") == "PLAYING" && change.at("Volume") == "32",
            "GENA follows only the correct instance and channel");
    const auto outer = discovery::parse_upnp_last_change(
        "<e:propertyset xmlns:e=\"urn:schemas-upnp-org:event-1-0\"><e:property><LastChange>" +
        discovery::upnp_xml_escape("<Event><InstanceID val=\"0\"><TransportState "
                                   "val=\"PAUSED_PLAYBACK\"/></InstanceID></Event>") +
        "</LastChange></e:property></e:propertyset>");
    require(outer.at("TransportState") == "PAUSED_PLAYBACK",
            "escaped LastChange is decoded exactly once");
    require(output::renderer_time_ms("12:34:56.125") == 45296125, "fractional duration");
    require(!output::renderer_time_ms("NOT_IMPLEMENTED") && !output::renderer_time_ms("0:90:01"),
            "invalid renderer times do not become zero");
    auto format = output::renderer_stream_format("http-get:*:audio/mpeg:*,http-get:*:audio/flac:*",
                                                 "audio/mpeg", false);
    require(format && !*format, "compatible originals stay original");
    format = output::renderer_stream_format("http-get:*:audio/flac:*", "audio/flac", true);
    require(format && *format && (**format).codec == output::StreamCodec::flac,
            "segments are converted even when the codec is supported");
    format = output::renderer_stream_format("http-get:*:audio/x-wav:*", "application/octet-stream",
                                            false);
    require(format && *format && (**format).codec == output::StreamCodec::wav,
            "unknown formats get PCM WAV fallback");
    require(!output::renderer_stream_format("http-get:*:*:*", "audio/flac", false),
            "wildcards do not invent codec support");
    require(!output::renderer_stream_format("rtsp-rtp-udp:*:audio/flac:*", "audio/flac", false),
            "only HTTP sinks qualify");
    output::StreamRequest high_rate{
        .raw_path = "/track.flac", .format = {}, .selection = {}, .segment = {}, .artwork = false};
    high_rate = output::renderer_compatible_request(std::move(high_rate), *parsed, 192'000);
    require(high_rate.format && high_rate.format->codec == output::StreamCodec::flac &&
                high_rate.format->sample_rate_cap == 48'000,
            "high-rate Sonos sources become 48 kHz lossless streams");
    const auto capped_query = output::stream_query(high_rate);
    const auto decoded_cap = output::parse_stream_query(capped_query);
    require(decoded_cap && *decoded_cap == high_rate,
            "the signed stream query carries the renderer sample-rate cap");
    output::StreamRequest ordinary_rate{
        .raw_path = "/track.flac", .format = {}, .selection = {}, .segment = {}, .artwork = false};
    ordinary_rate = output::renderer_compatible_request(std::move(ordinary_rate), *parsed, 48'000);
    require(!ordinary_rate.format, "Sonos-compatible source rates stay original");
    const auto didl = output::renderer_didl("http://host/stream?a=1&b=2", "audio/flac", 180000,
                                            "A < B", "Artist", "Album", "http://host/cover");
    require(didl.find("duration=\"0:03:00\"") != std::string::npos &&
                didl.find("A &lt; B") != std::string::npos &&
                didl.find("&amp;b=2") != std::string::npos,
            "DIDL escapes metadata, URL and carries duration");

    auto renderer = std::make_shared<Renderer>();
    unsigned occurrence = 0;
    output::UpnpAudition audition{
        "uuid:speaker", renderer,
        [&occurrence](const output::StreamRequest& source,
                      const discovery::UpnpRenderer&) -> core::Result<output::RendererTrack> {
            return output::RendererTrack{.source = source,
                                         .url = "http://engine/stream?ticket=one&occurrence=" +
                                                std::to_string(++occurrence),
                                         .metadata = "didl",
                                         .duration_ms = 180000,
                                         .expires = {}};
        },
        false};
    require(!audition.online(), "restored output starts offline");
    audition.update(*parsed);
    require(audition.load_and_play({.raw_path = "/track.flac"}, {}).has_value(), "load renderer");
    audition.poll();
    require(audition.snapshot().state == audio::LocalAuditionState::playing,
            "renderer reports playing");
    renderer->report["TransportState"] = "PAUSED_PLAYBACK";
    audition.poll();
    require(audition.snapshot().state == audio::LocalAuditionState::paused,
            "LastChange transport state takes precedence over polling");
    audition.poll();
    require(audition.snapshot().state == audio::LocalAuditionState::playing,
            "polling resumes after the event is consumed");
    require(audition.queue_gapless_next({.raw_path = "/track.flac"}, {}, 42).has_value(),
            "arm duplicate occurrence");
    const auto first = renderer->uri;
    renderer->uri = renderer->next;
    require(renderer->uri != first, "duplicate occurrences have distinct URLs");
    audition.poll();
    require(audition.snapshot().chain_transitions == 1 &&
                audition.snapshot().occurrence_token == 42 &&
                audition.snapshot().next_raw_path.empty(),
            "one confirmed handoff carries occurrence identity");
    audition.poll();
    require(audition.snapshot().chain_transitions == 1,
            "repeated reports do not count handoff twice");
    require(audition.seek_to_seconds(12).has_value(), "seek works");
    audition.poll();
    require(audition.snapshot().position_sample == 12000, "position reported in milliseconds");
    require(!audition.seek_to_seconds(std::numeric_limits<double>::quiet_NaN()),
            "invalid seek rejected");
    require(audition.pause().has_value() &&
                audition.snapshot().state == audio::LocalAuditionState::paused,
            "pause");
    require(audition.play().has_value(), "resume");
    audition.poll();
    renderer->fail = true;
    audition.poll();
    require(audition.snapshot().state == audio::LocalAuditionState::paused &&
                audition.snapshot().error,
            "network failure pauses, never advances");
    renderer->fail = false;
    audition.poll();
    require(audition.snapshot().state == audio::LocalAuditionState::playing, "polling recovers");
    renderer->reject_next = true;
    require(!audition.queue_gapless_next({.raw_path = "/next.flac"}, {}, 43),
            "unsupported next returns ordinary progression to the player");
    renderer->state = "STOPPED";
    audition.poll();
    require(audition.snapshot().state == audio::LocalAuditionState::ended,
            "renderer end drives normal progression");
    require(audition.set_replay_gain_mode(audio::ReplayGainMode::track).has_value(),
            "the engine's ReplayGain setting is taken, not refused");
    require(renderer->volume == 100 && audition.snapshot().effective_replay_gain_multiplier == 1.0F,
            "ReplayGain never changes device volume");
    require(audition.set_volume_percent(38).has_value() && renderer->volume == 38,
            "user volume works");
    require(audition.restore_paused({.raw_path = "/track.flac"}, {}, 20000, {}).has_value() &&
                renderer->state == "STOPPED",
            "restore seeks without playing audio");
    renderer->state = "STOPPED";
    audition.poll();
    require(audition.snapshot().state == audio::LocalAuditionState::paused,
            "restored stopped transport does not advance queue");
    renderer->position = "0:00:00";
    renderer->reject_seek_while_stopped = true;
    require(audition.restore_paused({.raw_path = "/track.flac"}, {}, 42000, {}).has_value(),
            "restore defers a seek rejected while stopped");
    require(audition.snapshot().state == audio::LocalAuditionState::paused &&
                audition.snapshot().position_sample == 42000,
            "deferred restore keeps its requested position");
    require(audition.play().has_value() && renderer->position == "0:00:42",
            "play makes the renderer seekable before restoring its position");
    audition.poll();
    require(audition.snapshot().state == audio::LocalAuditionState::playing &&
                audition.snapshot().position_sample == 42000,
            "output switching resumes at the saved position");
    renderer->ignore_play = true;
    renderer->state = "STOPPED";
    require(audition.load_and_play({.raw_path = "/unsupported.flac"}, {}).has_value(),
            "renderer may acknowledge a stream it cannot decode");
    for (int attempt = 0; attempt < 10; ++attempt) {
        audition.poll();
    }
    require(audition.snapshot().state == audio::LocalAuditionState::paused &&
                audition.snapshot().error && !audition.wants_playing(),
            "renderer that stays stopped reports an error instead of buffering forever");
    audition.poll();
    require(audition.snapshot().error.has_value(),
            "silent renderer failure remains visible until retry");
    parsed->online = false;
    audition.update(*parsed);
    require(!audition.online(), "byebye marks output offline");
    parsed->online = true;

    // A track restored while paused is not sent: the speaker may be playing
    // for someone else until it is played here.
    {
        auto busy = std::make_shared<Renderer>();
        busy->uri = "http://elsewhere/other";
        busy->state = "PLAYING";
        output::UpnpAudition restored{
            "uuid:speaker", busy,
            [](const output::StreamRequest& source,
               const discovery::UpnpRenderer&) -> core::Result<output::RendererTrack> {
                return output::RendererTrack{.source = source,
                                             .url = "http://engine/stream?ticket=restored",
                                             .metadata = "didl",
                                             .duration_ms = 180000,
                                             .expires = {}};
            },
            false};
        restored.update(*parsed);
        require(restored.restore_paused({.raw_path = "/track.flac"}, {}, 5000, {}).has_value() &&
                    busy->actions.empty() && busy->state == "PLAYING",
                "restoring sends the speaker nothing");
        require(restored.snapshot().state == audio::LocalAuditionState::paused &&
                    restored.snapshot().position_sample == 5000,
                "a restored track waits paused where it was");
        require(restored.play().has_value() &&
                    busy->uri == "http://engine/stream?ticket=restored" &&
                    busy->position == "0:00:05",
                "played, it goes to the speaker where it was left");
    }

    // The engine never waits on the network: commands return at once and
    // the worker talks to the speaker. A ticket about to expire is prepared
    // again when playing resumes, since the speaker fetches again.
    {
        auto slow = std::make_shared<Renderer>();
        slow->delay = std::chrono::milliseconds{300};
        std::atomic<int> prepared{0};
        output::UpnpAudition background{
            "uuid:speaker", slow,
            [&prepared](const output::StreamRequest& source,
                        const discovery::UpnpRenderer&) -> core::Result<output::RendererTrack> {
                const auto count = ++prepared;
                return output::RendererTrack{
                    .source = source,
                    .url = "http://engine/stream?ticket=" + std::to_string(count),
                    .metadata = "didl",
                    .duration_ms = 180000,
                    // The first goes stale a moment after it starts; the
                    // renewed one lasts.
                    .expires = count == 1 ? std::optional{std::chrono::system_clock::now() +
                                                          std::chrono::minutes{10} +
                                                          std::chrono::seconds{2}}
                                          : std::nullopt};
            },
            true};
        background.update(*parsed);
        const auto started = std::chrono::steady_clock::now();
        require(background.load_and_play({.raw_path = "/track.flac"}, {}).has_value(),
                "a load is accepted");
        require(std::chrono::steady_clock::now() - started < std::chrono::milliseconds{100},
                "a load does not wait on the renderer");
        require(background.snapshot().raw_path == "/track.flac" &&
                    background.snapshot().state == audio::LocalAuditionState::buffering,
                "what was asked shows at once");
        const auto eventually = [](const auto& condition) {
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds{10};
            while (!condition() && std::chrono::steady_clock::now() < until) {
                std::this_thread::sleep_for(std::chrono::milliseconds{20});
            }
            return condition();
        };
        require(eventually([&] {
                    return background.snapshot().state == audio::LocalAuditionState::playing;
                }),
                "the worker starts the speaker");
        require(background.pause().has_value() && background.play().has_value(),
                "pause and resume are accepted at once");
        require(eventually([&] {
                    const std::lock_guard guard{slow->mutex};
                    return prepared.load() >= 2 && slow->uri == "http://engine/stream?ticket=2";
                }),
                "an expiring ticket is renewed before the speaker needs it");
    }

    // UPnP ReplayGain: resolves mode, preamps, and peak protection into a
    // baked stream gain, keeps Off/unity on direct streaming, and re-arms any
    // queued next track when settings change.
    {
        formats::ReplayGainInfo tagged{
            .track_gain_db = -6.5, .track_peak = 0.8, .album_gain_db = -9.25, .album_peak = 0.9};
        require(
            !output::resolved_stream_gain_centidb(tagged, audio::ReplayGainMode::off).has_value(),
            "Off resolves to unity (no gain baked)");
        require(output::resolved_stream_gain_centidb(tagged, audio::ReplayGainMode::track) == -650,
                "Track mode uses track gain in centi-dB");
        require(output::resolved_stream_gain_centidb(tagged, audio::ReplayGainMode::album) == -925,
                "Album mode uses album gain when present");
        formats::ReplayGainInfo hot{
            .track_gain_db = 6.0, .track_peak = 0.8, .album_gain_db = {}, .album_peak = {}};
        const auto peak_limited =
            output::resolved_stream_gain_centidb(hot, audio::ReplayGainMode::track);
        require(peak_limited.has_value() && *peak_limited == 194,
                "peak protection caps positive gain at 1/peak");
        formats::ReplayGainInfo untagged{};
        require(!output::resolved_stream_gain_centidb(untagged, audio::ReplayGainMode::track)
                     .has_value(),
                "untagged track with zero without-gain preamp stays direct");
        require(output::resolved_stream_gain_centidb(
                    untagged, audio::ReplayGainMode::track,
                    audio::ReplayGainPreamps{.with_gain_db = 0.0F, .without_gain_db = -4.0F}) ==
                    -400,
                "untagged track uses without-gain preamp");

        auto rg_renderer = std::make_shared<Renderer>();
        std::vector<output::StreamRequest> prepared_requests;
        output::UpnpAudition rg_audition{
            "uuid:speaker", rg_renderer,
            [&prepared_requests](
                const output::StreamRequest& source,
                const discovery::UpnpRenderer&) -> core::Result<output::RendererTrack> {
                prepared_requests.push_back(source);
                const auto n = prepared_requests.size();
                return output::RendererTrack{.source = source,
                                             .url = "http://engine/stream?rg=" + std::to_string(n),
                                             .metadata = "didl",
                                             .duration_ms = 180000,
                                             .expires = {}};
            },
            false};
        rg_audition.update(*parsed);

        // Off: compatible FLAC streams directly with no format conversion.
        require(rg_audition.load_and_play({.raw_path = "/a.flac"}, tagged).has_value(),
                "Off load succeeds");
        require(prepared_requests.size() == 1U && !prepared_requests.back().format.has_value(),
                "Off keeps direct streaming for compatible files");
        require(rg_audition.snapshot().effective_replay_gain_multiplier == 1.0F,
                "Off reports unity multiplier");

        // Track mode with with-gain preamp: forces converted FLAC with baked gain.
        require(rg_audition.set_replay_gain_mode(audio::ReplayGainMode::track).has_value(),
                "Track mode accepted");
        require(rg_audition
                    .set_replay_gain_preamps(
                        audio::ReplayGainPreamps{.with_gain_db = 1.5F, .without_gain_db = -3.0F})
                    .has_value(),
                "preamps accepted");
        require(rg_audition.load_and_play({.raw_path = "/a.flac"}, tagged).has_value(),
                "Track load succeeds");
        require(prepared_requests.size() == 2U && prepared_requests.back().format.has_value() &&
                    prepared_requests.back().format->codec == output::StreamCodec::flac &&
                    prepared_requests.back().format->gain_centidb == -500,
                "Track mode +1.5 dB preamp bakes -5.00 dB into FLAC");
        require(rg_renderer->volume == 100, "ReplayGain never alters speaker volume");
        require(std::abs(rg_audition.snapshot().effective_replay_gain_multiplier -
                         audio::replay_gain_multiplier(
                             tagged, audio::ReplayGainMode::track,
                             audio::ReplayGainPreamps{.with_gain_db = 1.5F,
                                                      .without_gain_db = -3.0F})) < 0.001F,
                "snapshot reports effective ReplayGain multiplier");

        // Arm gapless next track, then switch to Album mode: next track re-arms with album gain.
        const formats::AudioSourceSelection selected{.stream_index = 1, .subsong_index = 0};
        const formats::SampleRange part{.start_sample = 48000, .end_sample = 96000};
        require(rg_audition
                    .queue_gapless_next(
                        {.raw_path = "/b.flac", .selection = selected, .segment = part}, tagged, 77)
                    .has_value(),
                "gapless next armed");
        require(prepared_requests.size() == 3U &&
                    prepared_requests.back().format->gain_centidb == -500,
                "armed next uses Track gain initially");
        require(rg_audition.set_replay_gain_mode(audio::ReplayGainMode::album).has_value(),
                "switching to Album mode succeeds");
        require(prepared_requests.size() == 4U && prepared_requests.back().format.has_value() &&
                    prepared_requests.back().format->gain_centidb == -775 &&
                    rg_renderer->next == "http://engine/stream?rg=4",
                "mode change re-arms queued next track with Album gain (-9.25 + 1.50 dB)");
        const auto queued = rg_audition.snapshot();
        require(queued.next_occurrence_token == 77 && queued.next_selection == selected &&
                    queued.next_segment == part && prepared_requests.back().selection == selected &&
                    prepared_requests.back().segment == part,
                "changing gain must keep the queued stream, segment and occurrence");
        require(rg_audition
                    .load_and_play({.raw_path = "/b.flac", .selection = selected, .segment = part},
                                   tagged)
                    .has_value(),
                "a selected segment can also start directly");
        require(prepared_requests.back().raw_path == "/b.flac" &&
                    prepared_requests.back().selection == selected &&
                    prepared_requests.back().segment == part && prepared_requests.back().format &&
                    prepared_requests.back().format->gain_centidb == -775,
                "direct playback must prepare the same segment and gain");
    }
    std::cout << "UPnP tests passed\n";
}
