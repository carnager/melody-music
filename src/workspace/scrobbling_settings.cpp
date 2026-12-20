// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/scrobbling_settings.hpp"

#include "workspace/workspace.hpp"

#include <QtConcurrent/QtConcurrentRun>

#include <utility>

namespace trackknife::bench {

ScrobblingSettings::ScrobblingSettings(Workspace& work, const QString& prefix, QObject* parent)
    : QObject(parent) {
    int remote = 0;
    for (const auto& engine : work.engines_) {
        const auto& source = engine->catalogue;
        if (!source || !source->endpoint()) {
            continue;
        }
        const bool local = engine->key.isLocal();
        auto id = prefix + (local ? QStringLiteral("-local") : QStringLiteral("-remote"));
        if (!local) {
            if (remote > 0) {
                id += QStringLiteral("-%1").arg(remote);
            }
            ++remote;
        }
        engines_.push_back({.name = local ? QStringLiteral("This computer") : source->name(),
                            .id = id,
                            .account = {},
                            .endpoint = *source->endpoint()});
    }
}

void ScrobblingSettings::setEngineState(int row, const QString& text,
                                        std::optional<QString> account) {
    auto& engine = engines_[static_cast<std::size_t>(row)];
    engine.state = text;
    if (account) {
        engine.account = std::move(*account);
    }
    emit enginesChanged();
}

void ScrobblingSettings::query(int row, std::function<Status(protocol::Client&)> request) {
    const auto& engine = engines_[static_cast<std::size_t>(row)];
    QtConcurrent::run([endpoint = engine.endpoint, request = std::move(request)] {
        auto client = protocol::Client::connect(endpoint);
        return client ? request(**client) : Status{QStringLiteral("Not reachable"), {}};
    }).then(this, [this, row](Status status) {
        setEngineState(row, status.text, std::move(status.account));
    });
}

} // namespace trackknife::bench
