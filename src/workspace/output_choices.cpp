// SPDX-License-Identifier: GPL-3.0-only

// Where the music sounds -- the engine's speakers and their devices -- and
// with how much buffer, as the engine followed reports it.

#include "workspace/output_choices.hpp"

#include "bench/bench_main_window_helpers.hpp"
#include "trackknife/audio/local_audition.hpp"
#include "workspace/workspace.hpp"
#include "workspace/workspace_view.hpp"

#include <QSettings>

#include <algorithm>
#include <chrono>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

namespace trackknife::bench {
namespace {

constexpr int minimum_custom_buffer_ms = 10;
constexpr int maximum_custom_buffer_ms = 10'000;
constexpr auto buffer_profile_settings_key = "playback/buffer-profile";
constexpr auto buffer_capacity_settings_key = "playback/buffer-capacity-ms";
constexpr auto buffer_threshold_settings_key = "playback/buffer-start-threshold-ms";

} // namespace

OutputChoices::OutputChoices(Workspace& workspace) : workspace_(workspace) {}

QString OutputChoices::bufferProfileLabel(const QString& profile) {
    if (profile == QStringLiteral("responsive")) {
        return QStringLiteral("Responsive");
    }
    if (profile == QStringLiteral("resilient")) {
        return QStringLiteral("Resilient");
    }
    if (profile == QStringLiteral("custom")) {
        return QStringLiteral("Custom");
    }
    return QStringLiteral("Balanced");
}

OutputChoices::PlaybackBufferPreference OutputChoices::loadPlaybackBufferPreference() {
    QSettings settings;
    const auto profile =
        settings.value(QString::fromLatin1(buffer_profile_settings_key), QStringLiteral("balanced"))
            .toString();
    const auto profile_bytes = utf8Bytes(profile);
    if (const auto preset = audio::playback_buffer_preset_from_id(profile_bytes)) {
        return {.profile = profile, .config = audio::playback_buffer_preset_config(*preset)};
    }
    if (profile == QStringLiteral("custom")) {
        bool capacity_ok = false;
        bool threshold_ok = false;
        const auto capacity =
            settings.value(QString::fromLatin1(buffer_capacity_settings_key)).toInt(&capacity_ok);
        const auto threshold =
            settings.value(QString::fromLatin1(buffer_threshold_settings_key)).toInt(&threshold_ok);
        const audio::PlaybackBufferDurationConfig config{
            .capacity = std::chrono::milliseconds{capacity},
            .start_threshold = std::chrono::milliseconds{threshold},
        };
        if (capacity_ok && threshold_ok && capacity >= minimum_custom_buffer_ms &&
            capacity <= maximum_custom_buffer_ms &&
            audio::valid_local_audition_buffer_config(config)) {
            return {.profile = profile, .config = config};
        }
    }
    return {.profile = QStringLiteral("balanced"),
            .config = audio::playback_buffer_preset_config(audio::PlaybackBufferPreset::balanced)};
}

void OutputChoices::configurePlaybackBuffer(const QString& profile, const int capacity_ms,
                                            const int start_threshold_ms) {
    const audio::PlaybackBufferDurationConfig config{
        .capacity = std::chrono::milliseconds{capacity_ms},
        .start_threshold = std::chrono::milliseconds{start_threshold_ms},
    };
    if (!audio::valid_local_audition_buffer_config(config)) {
        workspace_.view()->showMessage(QStringLiteral("Invalid playback buffer values"), 5'000);
        workspace_.view()->refreshPlaybackBufferChecks();
        return;
    }

    if (!workspace_.playingOnEngine()) {
        workspace_.view()->showMessage(QStringLiteral("Playback buffer unchanged: no engine"),
                                       5'000);
        workspace_.view()->refreshPlaybackBufferChecks();
        return;
    }
    // The engine's buffer, which it keeps. Settings mirror it so
    // the dialog shows the engine's value.
    workspace_.transport_->setBuffer(capacity_ms, start_threshold_ms);

    selected_buffer_profile_ = profile;
    QSettings settings;
    settings.setValue(QString::fromLatin1(buffer_profile_settings_key), profile);
    settings.setValue(QString::fromLatin1(buffer_capacity_settings_key), capacity_ms);
    settings.setValue(QString::fromLatin1(buffer_threshold_settings_key), start_threshold_ms);
    settings.sync();
    workspace_.view()->refreshPlaybackBufferChecks();

    const bool pending = workspace_.transport_->state().status != QStringLiteral("stopped");
    workspace_.view()->showMessage(
        QStringLiteral("%1 buffer · %2 ms capacity · %3 ms start%4")
            .arg(bufferProfileLabel(profile))
            .arg(capacity_ms)
            .arg(start_threshold_ms)
            .arg(pending ? QStringLiteral(" · applies next track") : QString{}),
        5'000);
}

void OutputChoices::selectOutput(const OutputMenu::Speaker& speaker, bool control) {
    // The destination may have gone away while the move was being confirmed.
    const auto target =
        std::ranges::find(output_choices_, speaker.id, &EnginePlayback::State::Output::id);
    if (target == output_choices_.end() || !target->online) {
        workspace_.view()->showMessage(QObject::tr("%1 is no longer available").arg(speaker.label),
                                       5'000);
        return;
    }
    if (workspace_.playingOnEngine()) {
        workspace_.transport_->selectOutput(
            speaker.id, control || speaker.control_only, speaker.source_stamp,
            speaker.confirm ? speaker.destination_stamp : std::string{});
    }
}

void OutputChoices::setOutputDevice(const std::optional<std::string>& target) {
    if (workspace_.playingOnEngine()) {
        workspace_.transport_->setOutput(target);
    }
}

void OutputChoices::refreshOutputs() {
    if (workspace_.playingOnEngine()) {
        workspace_.transport_->refreshOutputs();
    }
}

QString OutputChoices::outputLabel(const EnginePlayback::State::Output& output) const {
    // A machine has one name wherever it is listed: this computer is
    // "caprica" in its own engine's speakers as in the server's, where it
    // plays as an agent. Only an engine that gives no name is described.
    if (output.local && (output.name.empty() || output.name == "this machine")) {
        return output_choices_engine_.isLocal() ? QStringLiteral("This computer")
                                                : QStringLiteral("The server");
    }
    return displayText(output.name);
}

OutputChoices::OutputSummary OutputChoices::takeOutputs(const EnginePlayback::State& state) {
    OutputSummary summary;
    std::vector<std::pair<std::string, std::string>> choices;
    choices.reserve(state.devices.size());
    for (const auto& device : state.devices) {
        choices.emplace_back(device.name, device.description);
    }
    if (engine_output_seen_) {
        if (selected_device_available_ && !state.output_available) {
            workspace_.view()->showMessage(
                QStringLiteral("Audio output unavailable · playback paused"), 5'000);
        } else if (!selected_device_available_ && state.output_available &&
                   !state.output_suspended) {
            workspace_.view()->showMessage(
                QStringLiteral("Audio output available again · press Play to resume"), 5'000);
        } else if (!state.output_target && default_device_ &&
                   state.default_output != default_device_) {
            workspace_.view()->showMessage(QStringLiteral("System audio output changed"), 5'000);
        }
    }
    // The chosen agent going away and coming back is worth saying;
    // the music waits for it either way.
    const auto chosen = [](const std::vector<EnginePlayback::State::Output>& outputs) {
        const auto found = std::ranges::find_if(outputs, &EnginePlayback::State::Output::selected);
        return found == outputs.end() ? std::optional<EnginePlayback::State::Output>{}
                                      : std::optional{*found};
    };
    const auto was = chosen(output_choices_);
    const auto now = chosen(state.outputs);
    if (engine_output_seen_ && was && now && was->id == now->id && !now->local &&
        was->online != now->online) {
        workspace_.view()->showMessage(
            now->online
                ? QStringLiteral("%1 is back").arg(outputLabel(*now))
                : QStringLiteral("%1 went away · playback waits for it").arg(outputLabel(*now)),
            5'000);
    }
    const auto* playing = workspace_.linkOf(workspace_.transport_);
    const auto engine = playing != nullptr ? playing->key : EngineKey::local();
    // Keep the controlled queue reachable even if its speaker disconnects.
    auto speakers = state.outputs | std::views::filter([](const auto& output) {
                        return output.online || output.selected;
                    });
    const bool outputs_changed =
        engine != output_choices_engine_ || !std::ranges::equal(speakers, output_choices_);
    if (outputs_changed)
        output_choices_.assign(speakers.begin(), speakers.end());
    output_choices_engine_ = engine;
    engine_output_seen_ = true;
    summary.menu_changed = outputs_changed || choices != device_choices_ ||
                           state.output_target != selected_device_ ||
                           state.output_available != selected_device_available_ ||
                           state.default_output != default_device_;
    device_choices_ = std::move(choices);
    selected_device_ = state.output_target;
    default_device_ = state.default_output;
    selected_device_available_ = state.output_available;

    const auto label_of = [this](const std::string& name) {
        const auto found =
            std::ranges::find(device_choices_, name, &std::pair<std::string, std::string>::first);
        return found == device_choices_.end()
                   ? displayText(name)
                   : displayText(found->second.empty() ? found->first : found->second);
    };
    QString device_label = QStringLiteral("System default");
    if (selected_device_) {
        device_label = label_of(*selected_device_);
    } else if (default_device_) {
        device_label += QStringLiteral(" — %1").arg(label_of(*default_device_));
    }
    if (!state.output_available) {
        device_label += QStringLiteral(" (unavailable)");
    }

    // The profile is a name for a pair of numbers, and the engine keeps only
    // the numbers; a match against the presets recovers the name.
    auto profile = QStringLiteral("custom");
    for (const auto preset :
         {audio::PlaybackBufferPreset::responsive, audio::PlaybackBufferPreset::balanced,
          audio::PlaybackBufferPreset::resilient}) {
        const auto config = audio::playback_buffer_preset_config(preset);
        if (config.capacity.count() == state.buffer_capacity_ms &&
            config.start_threshold.count() == state.buffer_start_threshold_ms) {
            const auto id = audio::playback_buffer_preset_id(preset);
            profile = QString::fromLatin1(id.data(), static_cast<qsizetype>(id.size()));
        }
    }
    if (state.buffer_capacity_ms > 0 && profile != selected_buffer_profile_) {
        selected_buffer_profile_ = profile;
        QSettings settings;
        settings.setValue(QString::fromLatin1(buffer_profile_settings_key), profile);
        settings.setValue(QString::fromLatin1(buffer_capacity_settings_key),
                          static_cast<int>(state.buffer_capacity_ms));
        settings.setValue(QString::fromLatin1(buffer_threshold_settings_key),
                          static_cast<int>(state.buffer_start_threshold_ms));
        workspace_.view()->refreshPlaybackBufferChecks();
    }

    // Where the sound goes, on the button itself: music coming out of another
    // room is not something to have to hover to find out. Named when there is
    // a choice to have made -- an agent, or a device other than the default.
    const bool agents =
        std::ranges::any_of(output_choices_, [](const auto& output) { return !output.local; });
    // Nothing chosen yet: the engine's own speakers, by the same name.
    const auto own =
        std::ranges::find_if(output_choices_, [](const auto& output) { return output.local; });
    const auto engine_name =
        own != output_choices_.end()
            ? outputLabel(*own)
            : (engine.isLocal() ? QStringLiteral("This computer") : workspace_.engineName(engine));
    const auto speaker = now ? outputLabel(*now) : engine_name;
    if (now) {
        summary.icon = now->icon;
        summary.local = now->local;
    } else if (own != output_choices_.end()) {
        summary.icon = own->icon;
        summary.local = own->local;
    }
    const auto device = selected_device_ ? label_of(*selected_device_) : QString{};
    if (agents) {
        summary.shown = device.isEmpty() ? speaker : QStringLiteral("%1 · %2").arg(speaker, device);
    } else if (!device.isEmpty()) {
        summary.shown = device;
    }
    if (now && !now->online) {
        summary.shown += QStringLiteral(" (offline)");
    }
    summary.description = QStringLiteral("%1 → %2 → %3%4")
                              .arg(engine_name, speaker, device_label,
                                   now && !now->online ? QStringLiteral(" (offline)") : QString{});
    summary.selected_output = now ? QString::fromStdString(now->id) : QString{};
    summary.tooltip =
        QStringLiteral("Audio output: %1\nBuffer: %2 · %3 ms capacity · %4 ms start%5\n"
                       "Underruns: %6")
            .arg(summary.description)
            .arg(bufferProfileLabel(selected_buffer_profile_))
            .arg(state.buffer_capacity_ms)
            .arg(state.buffer_start_threshold_ms)
            .arg(state.buffer_pending ? QStringLiteral(" · applies next track") : QString{})
            .arg(state.underruns);
    if (!state.output_available) {
        summary.tooltip += QStringLiteral("\nPlayback is paused until an output is available");
    } else if (state.output_suspended) {
        summary.tooltip += QStringLiteral("\nReconnecting the audio output");
    }
    return summary;
}

OutputChoices::OutputMenu OutputChoices::outputMenu() const {
    OutputMenu menu;
    // With only local audio, the sound devices are the entire menu.
    menu.speakers_shown =
        std::ranges::any_of(output_choices_, [](const auto& output) { return !output.local; });
    if (menu.speakers_shown) {
        const auto chosen =
            std::ranges::find_if(output_choices_, &EnginePlayback::State::Output::selected);
        const bool occupied = chosen != output_choices_.end() && chosen->occupied;
        for (const auto& output : output_choices_) {
            auto label = outputLabel(output);
            QString tooltip;
            if (!output.online) {
                label += QStringLiteral(" (offline)");
                tooltip =
                    QObject::tr("Playback waits for this speaker. Choose another to move it.");
            }
            QString detail;
            if (output.occupied) {
                detail = displayText(output.track);
                if (detail.isEmpty())
                    detail = QObject::tr("Queued tracks");
                else if (output.status != "playing")
                    detail = QObject::tr("%1 · %2").arg(
                        output.status == "paused" ? QObject::tr("Paused") : QObject::tr("Queued"),
                        detail);
            }
            menu.speakers.push_back(OutputMenu::Speaker{
                .id = output.id,
                .label = std::move(label),
                .tooltip = std::move(tooltip),
                .checked = output.selected,
                .icon = output.icon,
                .local = output.local,
                .detail = detail,
                .source_name = chosen != output_choices_.end() ? outputLabel(*chosen) : QString{},
                .source_stamp = chosen != output_choices_.end() ? chosen->stamp : std::string{},
                .destination_stamp = output.stamp,
                .confirm = occupied && output.occupied && !output.selected,
                .control_only = !occupied && output.occupied});
        }

        menu.devices_heading = chosen != output_choices_.end()
                                   ? QStringLiteral("Sound device on %1").arg(outputLabel(*chosen))
                                   : QStringLiteral("Sound device");
    }
    const auto add_device = [this, &menu](const QString& label, std::optional<std::string> target,
                                          const bool enabled = true) {
        const bool checked = target == selected_device_;
        menu.devices.push_back(OutputMenu::Device{
            .target = std::move(target), .label = label, .checked = checked, .enabled = enabled});
    };
    add_device(QStringLiteral("System default"), std::nullopt);
    for (const auto& [name, description] : device_choices_) {
        add_device(displayText(description.empty() ? name : description), name);
    }
    if (selected_device_ && std::ranges::none_of(device_choices_, [this](const auto& choice) {
            return choice.first == *selected_device_;
        })) {
        add_device(QStringLiteral("%1 (unavailable)").arg(displayText(*selected_device_)),
                   selected_device_, false);
    }
    return menu;
}

} // namespace trackknife::bench
