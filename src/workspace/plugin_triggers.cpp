// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/plugin_triggers.hpp"

#include "bench/desktop_notifier.hpp"
#include "workspace/plugin_host.hpp"
#include "workspace/workspace.hpp"
#include "workspace/workspace_view.hpp"

#include <QClipboard>
#include <QGuiApplication>

#include <algorithm>
#include <chrono>
#include <utility>

namespace trackknife::bench {

// The program, interval and queued follow-up all stop with this trigger.
struct PluginTriggers::Run final : QObject {
    explicit Run(Workspace& owner) : workspace(owner) {
        connect(&every, &QTimer::timeout, this, [this] { request(When::every); });
    }

    Workspace& workspace;
    Plugin plugin;
    PluginTrigger trigger;
    QJsonObject settings;
    QTimer every;
    bool running{false};
    std::optional<When> again;
    std::vector<AlbumArrival> waiting;

    void request(When when, const std::vector<AlbumArrival>& albums = {});
    void report(const PluginOutcome& outcome, const QString& label, bool by_hand);
};

PluginTriggers::PluginTriggers(Workspace& workspace) : QObject(&workspace), workspace_(workspace) {
    settle_.setSingleShot(true);
    connect(&settle_, &QTimer::timeout, this, [this] { dispatch(When::library_changed, {}); });
}

PluginTriggers::~PluginTriggers() = default;

void PluginTriggers::reload(const PluginHost& host) {
    // Saving settings keeps a running conversion and its pending albums.
    std::vector<std::unique_ptr<Run>> kept;
    for (const auto& plugin : host.enabledPlugins()) {
        for (const auto& trigger : plugin.triggers) {
            const auto found = std::ranges::find_if(runs_, [&](const auto& old) {
                return old && old->plugin.name == plugin.name && old->trigger.id == trigger.id;
            });
            auto& run = kept.emplace_back(found == runs_.end() ? std::make_unique<Run>(workspace_)
                                                               : std::move(*found));
            run->plugin = plugin;
            run->trigger = trigger;
            run->settings = host.settingsFor(plugin);
            run->every.stop();
            if (const auto minutes = pluginTriggerMinutes(plugin, trigger); minutes > 0) {
                run->every.start(std::chrono::minutes{minutes});
            }
        }
    }
    runs_ = std::move(kept);
    if (!std::exchange(started_, true)) {
        QTimer::singleShot(0, this, [this] { dispatch(When::start, {}); });
    }
}

void PluginTriggers::libraryChanged() {
    if (std::ranges::any_of(runs_, [](const auto& run) {
            return std::ranges::contains(run->trigger.on, When::library_changed);
        })) {
        bool number = false;
        const auto seconds = qEnvironmentVariableIntValue("MELODY_LIBRARY_SETTLE_SECONDS", &number);
        settle_.start(std::chrono::seconds{number && seconds >= 0 ? seconds : 30});
    }
}

void PluginTriggers::albumsAdded(const std::vector<AlbumArrival>& albums) {
    dispatch(When::albums_added, albums);
}

void PluginTriggers::runByHand(const QString& plugin, const QString& id) {
    for (const auto& run : runs_) {
        if (run->plugin.name == plugin && run->trigger.id == id &&
            std::ranges::contains(run->trigger.on, When::hand)) {
            run->request(When::hand);
            return;
        }
    }
}

void PluginTriggers::dispatch(const When when, const std::vector<AlbumArrival>& albums) {
    for (const auto& run : runs_) {
        if (std::ranges::contains(run->trigger.on, when)) {
            run->request(when, albums);
        }
    }
}

void PluginTriggers::Run::request(const When when, const std::vector<AlbumArrival>& albums) {
    if (running) {
        again = when;
        waiting.insert(waiting.end(), albums.begin(), albums.end());
        return;
    }
    running = true;
    const auto [engine, folders] = workspace.pluginLibrary(workspace.libraryKey());
    std::vector<PluginTrack> tracks;
    for (const auto& album : albums) {
        for (const auto& path : album.paths) {
            tracks.push_back(PluginTrack{.path = path,
                                         .title = {},
                                         .artist = album.artist,
                                         .album = album.album,
                                         .album_artist = album.artist,
                                         .date = album.date,
                                         .track_number = {}});
        }
    }
    auto input = pluginTriggerInput(trigger, when, engine, pluginAlbums(std::move(tracks), folders),
                                    folders, settings);
    const bool by_hand = when == When::hand;
    const auto label = trigger.label.isEmpty() ? plugin.title : trigger.label;
    if (by_hand) {
        workspace.view()->showMessage(QStringLiteral("%1…").arg(label), 0);
    }
    runPluginTrigger(plugin, trigger, std::move(input), this,
                     [this, label, by_hand](const PluginOutcome& outcome) {
                         running = false;
                         report(outcome, label, by_hand);
                         if (const auto next = std::exchange(again, std::nullopt)) {
                             QTimer::singleShot(0, this,
                                                [this, next, queued = std::exchange(waiting, {})] {
                                                    request(*next, queued);
                                                });
                         }
                     });
}

void PluginTriggers::Run::report(const PluginOutcome& outcome, const QString& label, bool by_hand) {
    if (!outcome.succeeded) {
        const auto message = QStringLiteral("%1 failed: %2").arg(label, outcome.text);
        workspace.view()->showMessage(message, 10'000);
        if (workspace.notifier_ != nullptr) {
            workspace.notifier_->announce(plugin.title, message);
        }
        return;
    }
    if (trigger.copy && !outcome.text.isEmpty()) {
        QGuiApplication::clipboard()->setText(outcome.text);
    }
    if (trigger.notify && workspace.notifier_ != nullptr && !outcome.text.isEmpty()) {
        workspace.notifier_->announce(plugin.title,
                                      trigger.copy ? QStringLiteral("%1 (copied)").arg(outcome.text)
                                                   : outcome.text);
    }
    if (by_hand) {
        workspace.view()->showMessage(outcome.text.isEmpty()
                                          ? QStringLiteral("%1: done").arg(label)
                                          : QStringLiteral("%1: %2").arg(label, outcome.text),
                                      6'000);
    }
}

} // namespace trackknife::bench
