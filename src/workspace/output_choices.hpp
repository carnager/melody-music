// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// Where the music sounds -- the engine's speakers and their sound devices --
// and with how much buffer: taken from each state the engine followed
// reports, and offered as a menu. Part of a Workspace.

#include "bench/engine_key.hpp"
#include "bench/engine_playback.hpp"
#include "trackknife/audio/local_playback.hpp"

#include <QString>

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace trackknife::bench {

class Workspace;

class OutputChoices final {
  public:
    explicit OutputChoices(Workspace& workspace);

    // Where it sounds. Taken from each state -- saying
    // what changed since the last -- and offered as a menu of the engine's
    // speakers and the chosen one's devices.
    struct OutputSummary {
        // Empty when there is no choice to show: the engine's own default.
        QString shown;
        QString tooltip;
        QString description;
        QString selected_output;
        // The active speaker's chosen icon (or empty) and whether it is the
        // engine's own audio, for the header pill's Lucide icon.
        std::string icon;
        bool local{false};
        bool menu_changed{false};
    };
    struct OutputMenu {
        struct Speaker {
            std::string id;
            QString label;
            QString tooltip;
            bool checked{false};
            // The icon chosen for it, or empty; and whether it is
            // an engine's own audio, which has an icon of its own.
            std::string icon;
            bool local{false};
            QString detail;
            QString source_name;
            std::string source_stamp;
            std::string destination_stamp;
            bool confirm{false};
            bool control_only{false};
        };
        struct Device {
            std::optional<std::string> target;
            QString label;
            bool checked{false};
            bool enabled{true};
        };
        bool speakers_shown{false};
        std::vector<Speaker> speakers;
        QString devices_heading;
        std::vector<Device> devices;
    };
    [[nodiscard]] OutputSummary takeOutputs(const EnginePlayback::State& state);
    [[nodiscard]] OutputMenu outputMenu() const;
    [[nodiscard]] QString outputLabel(const EnginePlayback::State::Output& output) const;
    // The engine's playback buffer, by profile; Settings mirror it.
    struct PlaybackBufferPreference {
        QString profile;
        audio::PlaybackBufferDurationConfig config;
    };
    [[nodiscard]] static QString bufferProfileLabel(const QString& profile);
    [[nodiscard]] static PlaybackBufferPreference loadPlaybackBufferPreference();
    void configurePlaybackBuffer(const QString& profile, int capacity_ms, int start_threshold_ms);
    void selectOutput(const OutputMenu::Speaker& speaker, bool control);
    void setOutputDevice(const std::optional<std::string>& target);
    void refreshOutputs();

    QString selected_buffer_profile_{QStringLiteral("balanced")};
    std::vector<std::pair<std::string, std::string>> device_choices_;
    std::optional<std::string> selected_device_;
    std::optional<std::string> default_device_;
    bool selected_device_available_{true};
    // Online speakers and the one under control, in the engine's order.
    std::vector<EnginePlayback::State::Output> output_choices_;
    // Whether those are an engine elsewhere's, which names its own audio
    // differently.
    EngineKey output_choices_engine_{EngineKey::local()};
    // Whether an engine state has been seen, so the first one does not read
    // as the output changing.
    bool engine_output_seen_{false};

  private:
    Workspace& workspace_;
};

} // namespace trackknife::bench
