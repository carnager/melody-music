// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/scrobbling_settings.hpp"

#include "workspace/workspace.hpp"

#include <QtConcurrent/QtConcurrentRun>

#include <chrono>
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

ScrobblingSettings::Status ScrobblingSettings::described(const protocol::Json& status,
                                                         bool lastfm) {
    const auto user = status.find("user");
    const auto enabled = status.value("enabled", false);
    if (user == status.end() || !user->is_string() || (lastfm && !enabled)) {
        return {lastfm ? QStringLiteral("Not scrobbling")
                       : QStringLiteral("Not submitting listens"),
                QString{}};
    }
    auto account = QString::fromStdString(user->get<std::string>());
    if (!lastfm) {
        account = QStringLiteral("%1 at %2")
                      .arg(account, QString::fromStdString(status.value("server", std::string{})));
        if (!enabled) {
            return {QString::fromStdString(status.value("message", std::string{})), account};
        }
    }
    const auto description = lastfm ? QStringLiteral("Scrobbling as %1%2 · %3 waiting")
                                    : QStringLiteral("Submitting as %1%2 · %3 waiting");
    return {description
                .arg(account, status.value("library_only", false) ? QStringLiteral(", library only")
                                                                  : QString{})
                .arg(status.value("pending", 0)),
            account};
}

ScrobblingSettings::Status ScrobblingSettings::request(const protocol::Endpoint& endpoint,
                                                       const std::string& method,
                                                       protocol::Json params) {
    using namespace std::chrono_literals;
    const bool lastfm = method.starts_with("lastfm.");
    const bool session = method == "lastfm.set_session";
    auto client = protocol::Client::connect(endpoint);
    if (!client) {
        if (session) {
            return {QStringLiteral("Not reachable: %1")
                        .arg(QString::fromStdString(client.error().message)),
                    std::nullopt};
        }
        return {QStringLiteral("Not reachable"), QString{}};
    }
    auto answer = (*client)->call(method, std::move(params), lastfm ? (session ? 10s : 3s) : 15s);
    if (answer) {
        if (session) {
            const auto user = QString::fromStdString(answer->value("user", std::string{}));
            return {QStringLiteral("Scrobbling as %1").arg(user), user};
        }
        return described(*answer, lastfm);
    }
    auto error = QString::fromStdString(answer.error().message);
    if (session || (!lastfm && method != "listenbrainz.status")) {
        error = QStringLiteral("Not handed over: %1").arg(error);
    }
    if (lastfm) {
        return {error, std::nullopt};
    }
    // A refused replacement can leave a previous account in use.
    auto status = (*client)->call("listenbrainz.status", protocol::Json::object(), 3s);
    return {error, status ? described(*status, false).account : std::optional{QString{}}};
}

void ScrobblingSettings::call(int row, std::string method, protocol::Json params,
                              const QString& doing) {
    if (row < 0 || row >= static_cast<int>(engines_.size())) {
        return;
    }
    auto& engine = engines_[static_cast<std::size_t>(row)];
    auto send = [endpoint = engine.endpoint, method = std::move(method),
                 params = std::move(params)]() mutable {
        return request(endpoint, method, std::move(params));
    };
    // Only the latest reply paints this row. Run changes in click order,
    // with no waiting on the UI thread or between different engines.
    if (!engine.reply) {
        engine.reply = new QFutureWatcher<Status>(this);
        connect(engine.reply, &QFutureWatcherBase::finished, this,
                [this, row, watcher = engine.reply] {
                    if (watcher->isFinished()) {
                        auto status = watcher->result();
                        setEngineState(row, status.text, std::move(status.account));
                    }
                });
    }
    auto previous = engine.reply->future();
    if (previous.isFinished()) {
        engine.reply->setFuture(QtConcurrent::run(std::move(send)));
    } else {
        engine.reply->setFuture(
            previous.then(QtFuture::Launch::Async,
                          [send = std::move(send)](const Status&) mutable { return send(); }));
    }
    if (!doing.isEmpty()) {
        setEngineState(row, doing);
    }
}

} // namespace trackknife::bench
