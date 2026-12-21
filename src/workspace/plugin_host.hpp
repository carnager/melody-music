// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "workspace/plugins.hpp"

#include <QByteArray>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>

#include <deque>
#include <functional>
#include <map>
#include <vector>

namespace trackknife::bench {

// Caches enabled plugin manifests and their settings so menus, panels,
// statuses, triggers and providers do not re-scan plugin folders or re-read
// plugin-secrets.conf on every click or track change. Also bounds concurrent
// action runs so bulk album selections cannot spawn unbounded subprocesses.
class PluginHost final : public QObject {
    Q_OBJECT

  public:
    struct Provided {
        Plugin plugin;
        PluginProvider provider;
    };

    static constexpr int default_max_concurrent_actions = 3;

    explicit PluginHost(QObject* parent = nullptr,
                        int max_concurrent_actions = default_max_concurrent_actions);

    void reload();

    [[nodiscard]] const std::vector<Plugin>& enabledPlugins() const noexcept { return plugins_; }
    [[nodiscard]] const Plugin* plugin(const QString& name) const;
    [[nodiscard]] QJsonObject settingsFor(const Plugin& plugin) const;
    [[nodiscard]] std::deque<Provided> providersFor(const QString& provides) const;

    // Ask in manifest order until a reply is accepted or the caller goes away.
    struct ProviderQuery {
        std::function<QByteArray(const Provided&, const QJsonObject&)> input;
        std::function<bool(const QString& title, const PluginOutcome&)> accept;
        std::function<void()> exhausted;
    };
    void askProviders(std::deque<Provided> providers, QObject& context, ProviderQuery query);

    void enqueueAction(const Plugin& plugin, const PluginAction& action, QByteArray input,
                       QObject& context, std::function<void(PluginOutcome)> done);

    [[nodiscard]] int activeActionCount() const noexcept { return active_actions_; }
    [[nodiscard]] int queuedActionCount() const noexcept {
        return static_cast<int>(action_queue_.size());
    }

  private:
    struct QueuedAction {
        PluginProgram program;
        QByteArray input;
        QPointer<QObject> context;
        std::function<void(PluginOutcome)> done;
    };

    void pumpActions();

    int max_concurrent_actions_{default_max_concurrent_actions};
    int active_actions_{0};
    std::vector<Plugin> plugins_;
    std::map<QString, QJsonObject> settings_by_plugin_;
    std::deque<QueuedAction> action_queue_;
};

} // namespace trackknife::bench
