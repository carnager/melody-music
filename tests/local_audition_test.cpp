// SPDX-License-Identifier: GPL-3.0-only

#include "test_checks.hpp"
#include "trackknife/audio/local_audition.hpp"
#include "trackknife/core/error.hpp"
#include "trackknife/core/stable_id.hpp"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <ranges>
#include <string_view>
#include <system_error>
#include <thread>

namespace {

using checks::failures;

void append_u16(std::array<unsigned char, 44>& header, const std::size_t offset,
                const std::uint16_t value) {
    header.at(offset) = static_cast<unsigned char>(value & 0xFFU);
    header.at(offset + 1U) = static_cast<unsigned char>((value >> 8U) & 0xFFU);
}

void append_u32(std::array<unsigned char, 44>& header, const std::size_t offset,
                const std::uint32_t value) {
    for (std::size_t byte = 0U; byte < 4U; ++byte) {
        header.at(offset + byte) =
            static_cast<unsigned char>((value >> static_cast<unsigned>(byte * 8U)) & 0xFFU);
    }
}

void write_silent_wave(const std::filesystem::path& path, const std::uint32_t frame_count) {
    constexpr std::uint32_t sample_rate = 48'000U;
    constexpr std::uint16_t channels = 1U;
    constexpr std::uint16_t bits_per_sample = 16U;
    const auto data_bytes = frame_count * (bits_per_sample / 8U);
    std::array<unsigned char, 44> header{};
    constexpr std::array riff{'R', 'I', 'F', 'F'};
    constexpr std::array wave{'W', 'A', 'V', 'E'};
    constexpr std::array format{'f', 'm', 't', ' '};
    constexpr std::array data{'d', 'a', 't', 'a'};
    std::ranges::copy(riff, header.begin());
    append_u32(header, 4U, 36U + data_bytes);
    std::ranges::copy(wave, header.begin() + 8);
    std::ranges::copy(format, header.begin() + 12);
    append_u32(header, 16U, 16U);
    append_u16(header, 20U, 1U);
    append_u16(header, 22U, channels);
    append_u32(header, 24U, sample_rate);
    append_u32(header, 28U, sample_rate * (bits_per_sample / 8U));
    append_u16(header, 32U, bits_per_sample / 8U);
    append_u16(header, 34U, bits_per_sample);
    std::ranges::copy(data, header.begin() + 36);
    append_u32(header, 40U, data_bytes);

    std::ofstream output{path, std::ios::binary};
    output.write(reinterpret_cast<const char*>(header.data()),
                 static_cast<std::streamsize>(header.size()));
    constexpr std::array<char, 2> silence{};
    for (std::uint32_t frame = 0U; frame < frame_count; ++frame) {
        output.write(silence.data(), static_cast<std::streamsize>(silence.size()));
    }
}

// Where the system says what this process has open; elsewhere nothing is known.
[[nodiscard]] bool open_descriptors_known() { return std::filesystem::exists("/proc/self/fd"); }

[[nodiscard]] bool holds_open(const std::filesystem::path& path) {
    if (!open_descriptors_known()) {
        return false;
    }
    return std::ranges::any_of(std::filesystem::directory_iterator{"/proc/self/fd"},
                               [&path](const std::filesystem::directory_entry& descriptor) {
                                   std::error_code gone;
                                   return std::filesystem::read_symlink(descriptor, gone) == path;
                               });
}

template <typename Predicate>
trackknife::audio::LocalAuditionSnapshot wait_for(trackknife::audio::LocalAuditionService& service,
                                                  Predicate predicate) {
    using namespace std::chrono_literals;
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    auto snapshot = service.snapshot();
    while (!predicate(snapshot) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(2ms);
        snapshot = service.snapshot();
    }
    return snapshot;
}

} // namespace

int main() {
    using namespace std::chrono_literals;
    using trackknife::audio::LocalAuditionState;
    using trackknife::audio::PlaybackBufferPreset;

    CHECK(trackknife::audio::playback_buffer_preset_id(PlaybackBufferPreset::responsive) ==
          "responsive");
    CHECK(trackknife::audio::playback_buffer_preset_from_id("balanced") ==
          PlaybackBufferPreset::balanced);
    CHECK(!trackknife::audio::playback_buffer_preset_from_id("unknown"));

    // Following the default, playback pauses when the device it played on
    // leaves -- not when the person picks another default, and never for a
    // chosen device, which suspends instead.
    {
        using trackknife::audio::default_output_left;
        using trackknife::audio::PipeWireDevice;
        const std::vector<PipeWireDevice> speakers{{.name = "speakers", .description = "Speakers"}};
        const std::vector<PipeWireDevice> both{{.name = "speakers", .description = "Speakers"},
                                               {.name = "headphones", .description = "Headphones"}};
        CHECK(default_output_left(std::string{"headphones"}, speakers, std::nullopt));
        CHECK(!default_output_left(std::string{"headphones"}, both, std::nullopt));
        CHECK(!default_output_left(std::nullopt, speakers, std::nullopt));
        CHECK(!default_output_left(std::string{"headphones"}, speakers, std::string{"speakers"}));
    }
    CHECK((trackknife::audio::playback_buffer_preset_config(PlaybackBufferPreset::responsive) ==
           trackknife::audio::PlaybackBufferDurationConfig{.capacity = 250ms,
                                                           .start_threshold = 50ms}));
    CHECK((trackknife::audio::playback_buffer_preset_config(PlaybackBufferPreset::balanced) ==
           trackknife::audio::PlaybackBufferDurationConfig{.capacity = 750ms,
                                                           .start_threshold = 100ms}));
    CHECK((trackknife::audio::playback_buffer_preset_config(PlaybackBufferPreset::resilient) ==
           trackknife::audio::PlaybackBufferDurationConfig{.capacity = 2'000ms,
                                                           .start_threshold = 250ms}));

    auto invalid_period = trackknife::audio::LocalAuditionService::create(
        {.buffer = {}, .output = {}, .producer_period = 0ms, .command_capacity = 4U});
    CHECK(!invalid_period);
    CHECK(invalid_period.error().code == trackknife::core::ErrorCode::invalid_argument);
    auto invalid_capacity = trackknife::audio::LocalAuditionService::create(
        {.buffer = {}, .output = {}, .producer_period = 1ms, .command_capacity = 0U});
    CHECK(!invalid_capacity);
    CHECK(invalid_capacity.error().code == trackknife::core::ErrorCode::invalid_argument);

    auto service = trackknife::audio::LocalAuditionService::create(
        {.buffer = {.capacity = 250ms, .start_threshold = 50ms},
         .output = {.stream_name = "Trackknife local audition integration test",
                    .target_object = std::nullopt,
                    .transition_timeout = 3s,
                    .exclusive = false},
         .producer_period = 2ms,
         .command_capacity = 16U});
    CHECK(service.has_value());
    if (!service) {
        return 1;
    }
    CHECK((*service)->snapshot().state == LocalAuditionState::empty);
    CHECK(((*service)->snapshot().configured_buffer ==
           trackknife::audio::PlaybackBufferDurationConfig{.capacity = 250ms,
                                                           .start_threshold = 50ms}));
    CHECK(!(*service)->snapshot().active_buffer);
    CHECK(!(*service)->set_buffer_config({.capacity = 0ms, .start_threshold = 0ms}).has_value());
    CHECK(!(*service)->set_buffer_config({.capacity = 11s, .start_threshold = 100ms}).has_value());
    const auto empty_path = (*service)->load_and_play({});
    CHECK(!empty_path);
    CHECK(!(*service)->queue_gapless_next({}));
    CHECK(empty_path.error().code == trackknife::core::ErrorCode::invalid_argument);

    const auto missing_path =
        (std::filesystem::temp_directory_path() /
         ("trackknife-missing-" + trackknife::core::StableId::random().to_string()))
            .native();
    const auto balanced_buffer =
        trackknife::audio::playback_buffer_preset_config(PlaybackBufferPreset::balanced);
    // A following load supersedes transport work, but not a setting queued
    // before it: the source must observe the latest buffer policy.
    CHECK((*service)->set_replay_gain_mode(trackknife::audio::ReplayGainMode::album).has_value());
    CHECK((*service)->set_buffer_config(balanced_buffer).has_value());
    CHECK((*service)->load_and_play({.raw_path = missing_path}).has_value());
    const auto missing = wait_for(**service, [](const auto& snapshot) {
        return snapshot.state == LocalAuditionState::failed;
    });
    CHECK(missing.state == LocalAuditionState::failed);
    CHECK(missing.raw_path == missing_path);
    CHECK(missing.error.has_value());
    CHECK(missing.configured_buffer == balanced_buffer);
    CHECK(missing.replay_gain_mode == trackknife::audio::ReplayGainMode::album);
    CHECK(!(*service)->set_replay_gain_mode(static_cast<trackknife::audio::ReplayGainMode>(99)));
    const auto responsive_buffer =
        trackknife::audio::playback_buffer_preset_config(PlaybackBufferPreset::responsive);
    CHECK((*service)->set_buffer_config(responsive_buffer).has_value());
    const auto responsive_configured = wait_for(**service, [&responsive_buffer](const auto& value) {
        return value.configured_buffer == responsive_buffer;
    });
    CHECK(responsive_configured.configured_buffer == responsive_buffer);

    // Volume is validated at the API boundary, survives without a source, and
    // is reapplied when the next source connects.
    const auto negative_volume = (*service)->set_volume_percent(-1);
    CHECK(!negative_volume);
    CHECK(negative_volume.error().code == trackknife::core::ErrorCode::invalid_argument);
    const auto oversized_volume = (*service)->set_volume_percent(101);
    CHECK(!oversized_volume);
    CHECK((*service)->set_volume_percent(40).has_value());
    const auto volume_set =
        wait_for(**service, [](const auto& snapshot) { return snapshot.volume_percent == 40; });
    CHECK(volume_set.volume_percent == 40);

    const auto path =
        std::filesystem::temp_directory_path() /
        ("trackknife-local-audition-" + trackknife::core::StableId::random().to_string() + ".wav");
    write_silent_wave(path, 480'000U);
    const auto resume_revision = trackknife::core::observe_local_source_revision(path.native());
    CHECK(resume_revision.has_value());
    if (resume_revision) {
        CHECK((*service)
                  ->restore_paused({.raw_path = path.native()}, *resume_revision, 1250)
                  .has_value());
        auto restored = wait_for(**service, [](const auto& snapshot) {
            return snapshot.state == LocalAuditionState::paused ||
                   snapshot.state == LocalAuditionState::failed;
        });
        CHECK(restored.state == LocalAuditionState::paused);
        CHECK(restored.position_sample == 60'000);
        CHECK(restored.output.state == trackknife::audio::PipeWireOutputState::unconnected);
        std::this_thread::sleep_for(30ms);
        CHECK((*service)->snapshot().position_sample == 60'000);
        CHECK((*service)
                  ->restore_paused({.raw_path = path.native(),
                                    .segment = trackknife::formats::SampleRange{48'000, 144'000}},
                                   *resume_revision, 500)
                  .has_value());
        restored = wait_for(**service, [](const auto& snapshot) {
            return snapshot.state == LocalAuditionState::paused ||
                   snapshot.state == LocalAuditionState::failed;
        });
        CHECK(restored.state == LocalAuditionState::paused);
        CHECK(restored.position_sample == 24'000); // relative to logical range
        auto stale = *resume_revision;
        ++stale.size;
        CHECK((*service)->restore_paused({.raw_path = path.native()}, stale, 1).has_value());
        CHECK(wait_for(**service, [](const auto& s) {
                  return s.state == LocalAuditionState::failed;
              }).state == LocalAuditionState::failed);
        CHECK((*service)
                  ->restore_paused({.raw_path = path.native()}, *resume_revision, 10'000)
                  .has_value());
        CHECK(wait_for(**service, [](const auto& s) {
                  return s.state == LocalAuditionState::failed;
              }).state == LocalAuditionState::failed);
        CHECK(!(*service)->restore_paused({.raw_path = path.native()}, *resume_revision, -1));
    }
    CHECK((*service)->load_and_play({.raw_path = path.native()}).has_value());
    auto active = wait_for(**service, [](const auto& snapshot) {
        return snapshot.state == LocalAuditionState::playing ||
               snapshot.state == LocalAuditionState::draining ||
               snapshot.state == LocalAuditionState::ended ||
               snapshot.state == LocalAuditionState::failed;
    });
    CHECK(active.source_revision.has_value());
    CHECK(active.replay_gain_mode == trackknife::audio::ReplayGainMode::album);

    const auto next_path = std::filesystem::path{
        path.native() + "-next-" + trackknife::core::StableId::random().to_string() + ".wav"};
    write_silent_wave(next_path, 48'000U);
    CHECK((*service)->queue_gapless_next({.raw_path = next_path.native()}).has_value());
    const auto queued = wait_for(**service, [&next_path](const auto& snapshot) {
        return snapshot.next_raw_path == next_path.native();
    });
    CHECK(queued.next_raw_path == next_path.native());
    CHECK(queued.next_source_revision.has_value());
    CHECK((*service)->clear_gapless_next().has_value());
    const auto next_cleared =
        wait_for(**service, [](const auto& snapshot) { return snapshot.next_raw_path.empty(); });
    CHECK(next_cleared.next_raw_path.empty());
    std::filesystem::remove(next_path);

    if (active.state == LocalAuditionState::failed) {
        std::cout << "SKIP: platform audio output unavailable: "
                  << (active.error ? active.error->message : "unknown error") << '\n';
        std::filesystem::remove(path);
        return failures == 0 ? 77 : 1;
    }
    CHECK(active.format.has_value());
    CHECK(active.format->sample_rate == 48'000);
    CHECK(active.format->channels == 1);
    CHECK((active.active_buffer == trackknife::audio::PlaybackBufferDurationConfig{
                                       .capacity = 250ms, .start_threshold = 50ms}));
    // The retained percent was applied cubically to the connected stream.
    CHECK(active.volume_percent == 40);
    CHECK(active.output.volume > 0.063 && active.output.volume < 0.065);
    CHECK((*service)->set_volume_percent(100).has_value());
    const auto volume_restored = wait_for(**service, [](const auto& snapshot) {
        return snapshot.volume_percent == 100 && snapshot.output.volume > 0.99;
    });
    CHECK(volume_restored.volume_percent == 100);

    CHECK((*service)->pause().has_value());
    const auto paused = wait_for(**service, [](const auto& snapshot) {
        return snapshot.state == LocalAuditionState::paused;
    });
    CHECK(paused.state == LocalAuditionState::paused);
    const auto paused_position = paused.position_sample;
    std::this_thread::sleep_for(30ms);
    CHECK((*service)->snapshot().position_sample == paused_position);

    // A new profile is published without resizing the ring beneath the RT
    // consumer. The active value changes on the following ordinary load.
    CHECK((*service)->set_buffer_config(balanced_buffer).has_value());
    const auto buffer_pending = wait_for(**service, [&balanced_buffer](const auto& snapshot) {
        return snapshot.configured_buffer == balanced_buffer;
    });
    CHECK(buffer_pending.configured_buffer == balanced_buffer);
    CHECK((buffer_pending.active_buffer == trackknife::audio::PlaybackBufferDurationConfig{
                                               .capacity = 250ms, .start_threshold = 50ms}));

    // Device selection: enumeration fills the snapshot, an explicit target
    // reconnects the paused source in place, and default restores it.
    const auto empty_target = (*service)->set_output_target(std::string{});
    CHECK(!empty_target);
    CHECK(empty_target.error().code == trackknife::core::ErrorCode::invalid_argument);
    CHECK((*service)->refresh_output_devices().has_value());
    const auto with_devices =
        wait_for(**service, [](const auto& snapshot) { return !snapshot.devices.empty(); });
    CHECK(!with_devices.devices.empty());
    CHECK(with_devices.device_generation > 0U);
    CHECK(!with_devices.device_monitor_error.has_value());
    CHECK(with_devices.output_target_available);
    if (!with_devices.devices.empty()) {
        const auto target = with_devices.devices.front().name;
        const auto unavailable_target = "trackknife.test.missing-output";
        CHECK((*service)->set_output_target(unavailable_target).has_value());
        const auto unavailable = wait_for(**service, [&unavailable_target](const auto& snapshot) {
            return snapshot.output_target == unavailable_target &&
                   !snapshot.output_target_available;
        });
        CHECK(!unavailable.output_target_available);
        CHECK(unavailable.output_suspended);
        CHECK(unavailable.state == LocalAuditionState::paused);
        CHECK(unavailable.position_sample == paused_position);
        CHECK(unavailable.output.state == trackknife::audio::PipeWireOutputState::unconnected);

        CHECK((*service)->set_output_target(target).has_value());
        const auto retargeted = wait_for(**service, [&target](const auto& snapshot) {
            return snapshot.output_target == target && snapshot.output_target_available &&
                   snapshot.state == LocalAuditionState::paused;
        });
        CHECK(retargeted.output_target == target);
        CHECK(retargeted.output_target_available);
        CHECK(!retargeted.output_suspended);
        CHECK(retargeted.state == LocalAuditionState::paused);
        CHECK(retargeted.position_sample == paused_position);
        CHECK((*service)->set_output_target(std::nullopt).has_value());
        const auto defaulted = wait_for(**service, [](const auto& snapshot) {
            return !snapshot.output_target.has_value() &&
                   snapshot.state == LocalAuditionState::paused;
        });
        CHECK(!defaulted.output_target.has_value());
    }

    CHECK((*service)->seek_to_sample(24'000).has_value());
    const auto sought = wait_for(**service, [](const auto& snapshot) {
        return snapshot.state == LocalAuditionState::paused && snapshot.position_sample == 24'000;
    });
    CHECK(sought.position_sample == 24'000);
    CHECK((*service)->play().has_value());
    const auto resumed = wait_for(**service, [](const auto& snapshot) {
        return snapshot.position_sample >= 36'000 || snapshot.state == LocalAuditionState::ended ||
               snapshot.state == LocalAuditionState::failed;
    });
    CHECK(resumed.state != LocalAuditionState::failed);
    CHECK(resumed.position_sample >= 36'000);
    CHECK(resumed.output.source_frames >= 12'000U);

    CHECK((*service)->stop().has_value());
    const auto stopped = wait_for(**service, [](const auto& snapshot) {
        return snapshot.state == LocalAuditionState::empty;
    });
    CHECK(stopped.state == LocalAuditionState::empty);
    CHECK(stopped.raw_path.empty());
    CHECK(stopped.position_sample == 0);

    constexpr trackknife::formats::SampleRange second_segment{
        .start_sample = 12'000,
        .end_sample = 24'000,
    };
    CHECK((*service)
              ->load_and_play({.raw_path = path.native(), .segment = second_segment})
              .has_value());
    const auto segment_playback = wait_for(**service, [](const auto& snapshot) {
        return (snapshot.segment.has_value() && snapshot.state != LocalAuditionState::loading) ||
               snapshot.state == LocalAuditionState::failed;
    });
    CHECK(segment_playback.state != LocalAuditionState::failed);
    CHECK(segment_playback.raw_path == path.native());
    CHECK(segment_playback.segment == second_segment);
    CHECK(segment_playback.active_buffer == balanced_buffer);
    CHECK(segment_playback.end_sample == 12'000);
    CHECK(segment_playback.position_sample >= 0);
    CHECK(segment_playback.position_sample <= 12'000);

    CHECK((*service)->stop().has_value());
    const auto cleared = wait_for(**service, [](const auto& snapshot) {
        return snapshot.state == LocalAuditionState::empty;
    });
    CHECK(cleared.state == LocalAuditionState::empty);

    // A mode change near a gapless boundary cannot recall PCM already in
    // the ring, but it must preserve that continuation's logical identity.
    CHECK((*service)->set_buffer_config(responsive_buffer).has_value());
    constexpr trackknife::formats::SampleRange first_part{.start_sample = 0, .end_sample = 48'000};
    constexpr trackknife::formats::SampleRange next_part{.start_sample = 48'000,
                                                         .end_sample = 96'000};
    CHECK(
        (*service)->load_and_play({.raw_path = path.native(), .segment = first_part}).has_value());
    const auto playing_first = wait_for(**service, [](const auto& snapshot) {
        return snapshot.state == LocalAuditionState::playing ||
               snapshot.state == LocalAuditionState::failed;
    });
    CHECK(playing_first.state == LocalAuditionState::playing);
    trackknife::formats::ReplayGainInfo next_gain;
    next_gain.track_gain_db = -3.0;
    constexpr std::uint64_t token = 27;
    CHECK((*service)
              ->queue_gapless_next({.raw_path = path.native(), .segment = next_part}, next_gain,
                                   token)
              .has_value());
    const auto approaching = wait_for(**service, [](const auto& snapshot) {
        return snapshot.position_sample >= 42'000 || snapshot.state == LocalAuditionState::failed;
    });
    CHECK(approaching.next_segment == next_part);
    CHECK(approaching.next_occurrence_token == token);
    CHECK(approaching.next_replay_gain_override == next_gain);
    CHECK((*service)->clear_gapless_next().has_value());
    CHECK((*service)
              ->queue_gapless_next({.raw_path = path.native(), .segment = first_part})
              .has_value());
    // A following setting gives an observable acknowledgement that both
    // queue commands above have run on the serialized worker.
    CHECK((*service)->set_replay_gain_mode(trackknife::audio::ReplayGainMode::track).has_value());
    const auto after_change = wait_for(**service, [](const auto& snapshot) {
        return snapshot.replay_gain_mode == trackknife::audio::ReplayGainMode::track;
    });
    CHECK(after_change.next_segment == next_part || after_change.segment == next_part);
    const auto crossed = wait_for(**service, [next_part](const auto& snapshot) {
        return snapshot.segment == next_part || snapshot.state == LocalAuditionState::failed;
    });
    CHECK(crossed.segment == next_part);
    CHECK(crossed.raw_path == path.native());
    CHECK(crossed.source_revision == approaching.next_source_revision);
    CHECK(crossed.occurrence_token == token);
    CHECK(crossed.replay_gain_override == next_gain);
    CHECK(crossed.next_occurrence_token == 0U);
    CHECK(!crossed.next_replay_gain_override);
    CHECK(!crossed.next_source_revision);
    CHECK(crossed.chain_transitions == playing_first.chain_transitions + 1U);
    CHECK((*service)->stop().has_value());

    std::filesystem::remove(path);

    // Offline: no device, rendered faster than it plays -- four seconds of
    // audio at sixteen times, so it ends in a quarter of the time, needing no
    // audio server.
    {
        const auto offline_path =
            std::filesystem::temp_directory_path() /
            ("trackknife-offline-audition-" + std::to_string(::getpid()) + ".wav");
        write_silent_wave(offline_path, 4U * 48'000U);
        trackknife::audio::LocalAuditionConfig offline_config;
        offline_config.output.offline_speed = 16.0;
        auto offline = trackknife::audio::LocalAuditionService::create(offline_config);
        CHECK(offline.has_value());
        if (offline) {
            const auto started = std::chrono::steady_clock::now();
            CHECK((*offline)->load_and_play({.raw_path = offline_path.native()}).has_value());
            const auto ended = wait_for(**offline, [](const auto& snapshot) {
                return snapshot.state == LocalAuditionState::ended ||
                       snapshot.state == LocalAuditionState::failed;
            });
            CHECK(ended.state == LocalAuditionState::ended);
            CHECK(ended.position_sample == 4 * 48'000);
            CHECK(std::chrono::steady_clock::now() - started < 2s);

            // A file that is open cannot be removed from every file system,
            // nor the folder it is in: stopped, none is held.
            CHECK(!open_descriptors_known() || holds_open(offline_path));
            CHECK((*offline)->stop().has_value());
            const auto stopped_offline = wait_for(**offline, [](const auto& snapshot) {
                return snapshot.state == LocalAuditionState::empty;
            });
            CHECK(stopped_offline.state == LocalAuditionState::empty);
            CHECK(!holds_open(offline_path));

            // Nothing is loaded, so there is nothing these could fail at.
            CHECK((*offline)->pause().has_value());
            CHECK((*offline)->seek_to_seconds(1.0).has_value());
            CHECK((*offline)
                      ->queue_gapless_next({.raw_path = offline_path.native()}, std::nullopt, 0U)
                      .has_value());
            CHECK((*offline)->stop().has_value());
            CHECK((*offline)->set_volume_percent(40).has_value());
            const auto idle = wait_for(
                **offline, [](const auto& snapshot) { return snapshot.volume_percent == 40; });
            CHECK(idle.volume_percent == 40);
            CHECK(idle.state == LocalAuditionState::empty);
            CHECK(!idle.error);
            CHECK(!holds_open(offline_path));
        }
        std::filesystem::remove(offline_path);
    }
    return failures == 0 ? 0 : 1;
}
