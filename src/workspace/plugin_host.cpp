// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/plugin_host.hpp"

#include <algorithm>
#include <memory>
#include <utility>

namespace trackknife::bench {

PluginHost::PluginHost(QObject* parent, const int max_concurrent_actions)
    : QObject(parent), max_concurrent_actions_(std::max(1, max_concurrent_actions)) {}

void PluginHost::reload() {
    plugins_ = bench::enabledPlugins();
    settings_by_plugin_ = pluginSettings(plugins_);
}

const Plugin* PluginHost::plugin(const QString& name) const {
    const auto found = std::ranges::find(plugins_, name, &Plugin::name);
    return found != plugins_.end() ? &*found : nullptr;
}

QJsonObject PluginHost::settingsFor(const Plugin& plugin) const {
    if (const auto found = settings_by_plugin_.find(plugin.name);
        found != settings_by_plugin_.end()) {
        return found->second;
    }
    return pluginSettings(plugin);
}

std::vector<PluginHost::Provided> PluginHost::providersFor(const QString& provides) const {
    std::vector<Provided> matches;
    for (const auto& plugin : plugins_) {
        for (const auto& provider : plugin.providers) {
            if (provider.provides == provides) {
                matches.push_back(Provided{.plugin = plugin, .provider = provider});
            }
        }
    }
    return matches;
}

void PluginHost::enqueueAction(const Plugin& plugin, const PluginAction& action, QByteArray input,
                               QObject* context, std::function<void(PluginOutcome)> done) {
    action_queue_.push_back(QueuedAction{.plugin = plugin,
                                         .action = action,
                                         .input = std::move(input),
                                         .context = context,
                                         .has_context = context != nullptr,
                                         .done = std::move(done)});
    pumpActions();
}

void PluginHost::pumpActions() {
    while (active_actions_ < max_concurrent_actions_ && !action_queue_.empty()) {
        auto next = std::move(action_queue_.front());
        action_queue_.pop_front();
        if (next.has_context && next.context.isNull()) {
            continue;
        }
        ++active_actions_;
        auto released = std::make_shared<bool>(false);
        const QPointer<PluginHost> self{this};
        auto release = [self, released] {
            if (*released) {
                return;
            }
            *released = true;
            if (!self.isNull()) {
                self->active_actions_ = std::max(0, self->active_actions_ - 1);
                self->pumpActions();
            }
        };
        if (next.has_context && !next.context.isNull()) {
            connect(next.context.data(), &QObject::destroyed, this, release);
        }
        runPluginAction(next.plugin, next.action, std::move(next.input), next.context.data(),
                        [release, done = std::move(next.done)](PluginOutcome outcome) mutable {
                            release();
                            if (done) {
                                done(std::move(outcome));
                            }
                        });
    }
}

} // namespace trackknife::bench
