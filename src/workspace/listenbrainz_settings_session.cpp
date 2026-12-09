// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/listenbrainz_settings_session.hpp"

#include "workspace/workspace.hpp"

#include <QFutureWatcher>
#include <QSettings>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <chrono>
#include <utility>

namespace trackknife::bench {
namespace {

const QString server_key = QStringLiteral("listenbrainz/server");
const QString token_key = QStringLiteral("listenbrainz/token");
const QString library_only_key = QStringLiteral("listenbrainz/library-only");

// What an engine's status says, as its row shows it, and the account it
// submits as -- empty for none.
[[nodiscard]] std::pair<QString, QString> described(const protocol::Json& status) {
    const auto user = status.value("user", protocol::Json{});
    if (!user.is_string()) {
        return {QStringLiteral("Not submitting listens"), {}};
    }
    const auto account = QStringLiteral("%1 at %2")
                             .arg(QString::fromStdString(user.get<std::string>()),
                                  QString::fromStdString(status.value("server", std::string{})));
    if (!status.value("enabled", false)) {
        return {QString::fromStdString(status.value("message", std::string{})), account};
    }
    return {QStringLiteral("Submitting as %1%2 · %3 waiting")
                .arg(account, status.value("library_only", false) ? QStringLiteral(", library only")
                                                                  : QString{})
                .arg(status.value("pending", 0)),
            account};
}

} // namespace

ListenBrainzSettingsSession::ListenBrainzSettingsSession(Workspace& work, QObject* parent)
    : QObject(parent), work_(work) {
    const QSettings settings;
    server_ = settings.value(server_key, QString::fromLatin1(default_server)).toString();
    token_ = settings.value(token_key).toString();
    library_only_ = settings.value(library_only_key, false).toBool();
    // The engines play, so they submit; the account is handed to each.
    if (work_.localCatalogue() && work_.localCatalogue()->endpoint()) {
        engines_.push_back({.name = QStringLiteral("This computer"),
                            .id = QStringLiteral("listenbrainz-engine-local"),
                            .account = {},
                            .endpoint = *work_.localCatalogue()->endpoint()});
    }
    for (int number = 0; const auto& engine : work_.engines_) {
        if (engine->key.isLocal() || engine->catalogue == nullptr ||
            !engine->catalogue->endpoint()) {
            continue;
        }
        engines_.push_back({.name = engine->catalogue->name(),
                            .id = number == 0
                                      ? QStringLiteral("listenbrainz-engine-remote")
                                      : QStringLiteral("listenbrainz-engine-remote-%1").arg(number),
                            .account = {},
                            .endpoint = *engine->catalogue->endpoint()});
        ++number;
    }
    for (int row = 0; row < static_cast<int>(engines_.size()); ++row) {
        ask(row);
    }
}

void ListenBrainzSettingsSession::setServer(const QString& server) {
    server_ = server;
    QSettings{}.setValue(server_key, server.trimmed());
    emit changed();
}

void ListenBrainzSettingsSession::setToken(const QString& token) {
    token_ = token;
    QSettings{}.setValue(token_key, token.trimmed());
    emit changed();
}

void ListenBrainzSettingsSession::setEngineState(const QString& id, const QString& state,
                                                 const QString& account) {
    const auto found = std::ranges::find(engines_, id, &Engine::id);
    if (found == engines_.end()) {
        return;
    }
    found->state = state;
    found->account = account;
    emit enginesChanged();
}

void ListenBrainzSettingsSession::ask(const int row) {
    call(row, "listenbrainz.status", protocol::Json::object(), {});
}

// Calls `method` on the engine in `row` off the window's thread and shows
// what it says of its account after.
void ListenBrainzSettingsSession::call(const int row, const char* method, protocol::Json params,
                                       const QString& doing) {
    if (row < 0 || row >= static_cast<int>(engines_.size())) {
        return;
    }
    const auto& engine = engines_[static_cast<std::size_t>(row)];
    if (!doing.isEmpty()) {
        setEngineState(engine.id, doing, engine.account);
    }
    using Answer = std::pair<QString, QString>;
    auto* watcher = new QFutureWatcher<Answer>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, id = engine.id] {
        watcher->deleteLater();
        const auto [text, account] = watcher->result();
        setEngineState(id, text, account);
    });
    watcher->setFuture(QtConcurrent::run([endpoint = engine.endpoint, method = std::string{method},
                                          params = std::move(params)]() -> Answer {
        auto client = protocol::Client::connect(endpoint);
        if (!client) {
            return {QStringLiteral("Not reachable"), {}};
        }
        // Handing over waits for the engine to ask the server.
        auto answer = (*client)->call(method, params, std::chrono::seconds{15});
        if (!answer) {
            const auto said = QString::fromStdString(answer.error().message);
            auto status = (*client)->call("listenbrainz.status", protocol::Json::object(),
                                          std::chrono::seconds{3});
            (*client)->close();
            const auto account = status ? described(*status).second : QString{};
            return {method == "listenbrainz.status"
                        ? said
                        : QStringLiteral("Not handed over: %1").arg(said),
                    account};
        }
        (*client)->close();
        return described(*answer);
    }));
}

void ListenBrainzSettingsSession::useAccount(const int row) {
    if (!canUse()) {
        return;
    }
    call(row, "listenbrainz.set_account",
         protocol::Json{{"server", server_.trimmed().toStdString()},
                        {"token", token_.trimmed().toStdString()},
                        {"library_only", library_only_}},
         QStringLiteral("Checking the token…"));
}

void ListenBrainzSettingsSession::stopUsing(const int row) {
    call(row, "listenbrainz.clear", protocol::Json::object(), QStringLiteral("Forgetting…"));
}

void ListenBrainzSettingsSession::setLibraryOnly(const bool on) {
    library_only_ = on;
    QSettings{}.setValue(library_only_key, on);
    for (int row = 0; row < static_cast<int>(engines_.size()); ++row) {
        if (!engines_[static_cast<std::size_t>(row)].account.isEmpty()) {
            call(row, "listenbrainz.set_options", protocol::Json{{"library_only", on}},
                 QStringLiteral("Telling it…"));
        }
    }
    emit changed();
}

} // namespace trackknife::bench
