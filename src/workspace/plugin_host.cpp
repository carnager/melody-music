// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/plugin_host.hpp"

#include <algorithm>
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

std::deque<PluginHost::Provided> PluginHost::providersFor(const QString& provides) const {
    std::deque<Provided> matches;
    for (const auto& plugin : plugins_) {
        for (const auto& provider : plugin.providers) {
            if (provider.provides == provides) {
                matches.push_back(Provided{.plugin = plugin, .provider = provider});
            }
        }
    }
    return matches;
}

void PluginHost::askProviders(std::deque<Provided> providers, QObject& context,
                              ProviderQuery query) {
    if (providers.empty()) {
        query.exhausted();
        return;
    }
    const auto& first = providers.front();
    const auto program = pluginProgram(first.plugin, first.provider);
    const QPointer self{this};
    const QPointer guard{&context};
    auto input = query.input(first, settingsFor(first.plugin));
    if (!self || !guard) {
        return;
    }
    providers.pop_front();
    program.start(std::move(input), context,
                  [self, guard, title = program.title, remaining = std::move(providers),
                   query = std::move(query)](const PluginOutcome& outcome) mutable {
                      if (!self || query.accept(title, outcome)) {
                          return;
                      }
                      if (self && guard) {
                          self->askProviders(std::move(remaining), *guard, std::move(query));
                      }
                  });
}

void PluginHost::enqueueAction(const Plugin& plugin, const PluginAction& action, QByteArray input,
                               QObject& context, std::function<void(PluginOutcome)> done) {
    action_queue_.push_back(QueuedAction{.program = pluginProgram(plugin, action),
                                         .input = std::move(input),
                                         .context = &context,
                                         .done = std::move(done)});
    pumpActions();
}

void PluginHost::pumpActions() {
    while (active_actions_ < max_concurrent_actions_ && !action_queue_.empty()) {
        auto next = std::move(action_queue_.front());
        action_queue_.pop_front();
        if (next.context.isNull()) {
            continue;
        }
        ++active_actions_;
        const auto release = [self = QPointer{this}] {
            if (self) {
                --self->active_actions_;
                self->pumpActions();
            }
        };
        // A cancelled program never answers. On normal completion, drop the
        // cancellation handler before returning the slot to the queue.
        const auto cancelled = connect(next.context.data(), &QObject::destroyed, this, release);
        next.program.start(
            std::move(next.input), *next.context,
            [cancelled, release, done = std::move(next.done)](PluginOutcome outcome) mutable {
                disconnect(cancelled);
                release();
                if (done) {
                    done(std::move(outcome));
                }
            });
    }
}

} // namespace trackknife::bench
