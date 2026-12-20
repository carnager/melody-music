// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/lastfm_settings_session.hpp"

#include "bench/lastfm_service.hpp"
#include "workspace/desktop_presence.hpp"
#include "workspace/workspace.hpp"

#include <QDesktopServices>
#include <QSettings>
#include <QUrl>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <chrono>
#include <expected>
#include <utility>

namespace trackknife::bench {
namespace {

[[nodiscard]] bool validCredential(const QString& value) {
    return value.size() == 32 && std::all_of(value.begin(), value.end(), [](QChar c) {
               return (c >= u'0' && c <= u'9') || (c >= u'a' && c <= u'f') ||
                      (c >= u'A' && c <= u'F');
           });
}

} // namespace

LastFmSettingsSession::LastFmSettingsSession(Workspace& work, QObject* parent)
    : ScrobblingSettings(work, QStringLiteral("lastfm-engine"), parent), work_(work),
      // A key kept for dynamic playlists once starts the form.
      key_(QSettings{}.value(QStringLiteral("lastfm/api-key")).toString()) {
    poll_.setObjectName(QStringLiteral("lastfm-auth-poll"));
    poll_.setSingleShot(true);
    poll_.setInterval(3000);
    deadline_.setObjectName(QStringLiteral("lastfm-auth-deadline"));
    deadline_.setSingleShot(true);
    deadline_.setInterval(5 * 60 * 1000);
    poll_.setParent(this);
    deadline_.setParent(this);
    refresh_.setParent(this);
    connect(&poll_, &QTimer::timeout, this, [this] { send(QStringLiteral("finish")); });
    connect(&deadline_, &QTimer::timeout, this, [this] {
        setWaiting(false);
        status_ = QStringLiteral("Authorization timed out. Connect again to retry.");
        emit changed();
    });
    if (work_.desktop_->lastfm_ != nullptr) {
        connect(work_.desktop_->lastfm_, &LastFmService::completed, this,
                &LastFmSettingsSession::received);
    }
    connect(&refresh_, &QTimer::timeout, this, [this] {
        if (!waiting_) {
            send(QStringLiteral("status"));
        }
    });
    refresh_.start(10000);

    for (int row = 0; row < static_cast<int>(engines_.size()); ++row) {
        ask(row);
    }
    send(QStringLiteral("status"));
}

void LastFmSettingsSession::setKey(const QString& key) {
    key_ = key;
    emit changed();
}

void LastFmSettingsSession::setSecret(const QString& secret) {
    secret_ = secret;
    emit changed();
}

QString LastFmSettingsSession::connectText() const {
    return credentials_saved_ ? QStringLiteral("Reconnect in browser…")
                              : QStringLiteral("Connect to Last.fm…");
}

bool LastFmSettingsSession::inUse(const int row) const {
    if (row < 0 || row >= static_cast<int>(engines_.size())) {
        return false;
    }
    const auto& user = engines_[static_cast<std::size_t>(row)].account;
    return !user.isEmpty() && user == work_.desktop_->lastfm_user_;
}

void LastFmSettingsSession::send(const QString& op, const QStringList& args) {
    if (work_.desktop_->lastfm_ == nullptr) {
        return;
    }
    if (op == QStringLiteral("begin") || op == QStringLiteral("finish")) {
        request_pending_ = true;
    }
    if (op != QStringLiteral("status") && op != QStringLiteral("finish")) {
        status_ = QStringLiteral("Working…");
        emit changed();
    }
    work_.desktop_->lastfm_->execute(op, args);
}

void LastFmSettingsSession::setWaiting(const bool active) {
    waiting_ = active;
    if (active) {
        deadline_.start();
    } else {
        poll_.stop();
        deadline_.stop();
    }
    emit changed();
}

void LastFmSettingsSession::connectAccount() {
    if (credentials_saved_) {
        setWaiting(true);
        send(QStringLiteral("begin"));
        return;
    }
    const auto api_key = key_.trimmed();
    const auto shared_secret = secret_.trimmed();
    if (!validCredential(api_key) || !validCredential(shared_secret)) {
        status_ = QStringLiteral("Paste the 32-character API key and shared secret "
                                 "from your Last.fm API account.");
        emit changed();
        return;
    }
    setWaiting(true);
    send(QStringLiteral("begin"), {api_key, shared_secret});
}

void LastFmSettingsSession::stopWaiting() {
    setWaiting(false);
    status_ = QStringLiteral("Stopped waiting for approval. Connect again to retry.");
    emit changed();
}

void LastFmSettingsSession::disconnectAccount() {
    setWaiting(false);
    send(QStringLiteral("disconnect"));
}

void LastFmSettingsSession::setLibraryOnly(const bool on) {
    library_only_ = on;
    send(QStringLiteral("library-only"), {on ? QStringLiteral("1") : QStringLiteral("0")});
    for (int row = 0; row < static_cast<int>(engines_.size()); ++row) {
        setEngineState(row, QStringLiteral("Telling it…"));
        const auto& engine = engines_[static_cast<std::size_t>(row)];
        QtConcurrent::run([endpoint = engine.endpoint, on] {
            auto client = protocol::Client::connect(endpoint);
            if (!client) {
                return QStringLiteral("Not reachable");
            }
            auto answer = (*client)->call("lastfm.set_options", {{"library_only", on}},
                                          std::chrono::seconds{3});
            return answer ? QString{} : QString::fromStdString(answer.error().message);
        }).then(this, [this, row](const QString& error) {
            if (error.isEmpty()) {
                ask(row);
            } else {
                setEngineState(row, error);
            }
        });
    }
}

void LastFmSettingsSession::received(const QString& op, const QJsonObject& state,
                                     const QString& error) {
    if (op == QStringLiteral("session")) {
        // One sign-in supplies every engine waiting for the account.
        for (const int row : std::exchange(waiting_for_session_, {})) {
            if (error.isEmpty()) {
                handOver(row, state);
            } else {
                setEngineState(row, error);
            }
        }
        return;
    }
    static const QStringList answered{QStringLiteral("status"), QStringLiteral("begin"),
                                      QStringLiteral("finish"), QStringLiteral("disconnect"),
                                      QStringLiteral("library-only")};
    if (!answered.contains(op)) {
        return;
    }
    const bool auth_reply = op == QStringLiteral("begin") || op == QStringLiteral("finish");
    if (auth_reply) {
        request_pending_ = false;
        if (!waiting_) {
            setWaiting(false);
            return;
        }
    }
    if (!error.isEmpty()) {
        // The provider's "not yet authorized" answer means keep waiting.
        if (op == QStringLiteral("finish") && error.contains(QStringLiteral("(code 14)"))) {
            poll_.start();
            return;
        }
        if (auth_reply) {
            setWaiting(false);
        }
        status_ = error;
        emit changed();
        return;
    }
    library_only_ = state.value("library_only").toBool();
    connected_ = state.value("connected").toBool();
    if (op == QStringLiteral("finish") && state.value("authorization_pending").toBool()) {
        poll_.start();
        emit changed();
        return;
    }
    if (op == QStringLiteral("finish")) {
        setWaiting(false);
    }
    credentials_saved_ = state.value("credentials_saved").toBool();
    if (op == QStringLiteral("begin")) {
        secret_.clear();
    }
    status_ = QStringLiteral("%1\n%2").arg(
        connected_ ? QStringLiteral("Connected as %1").arg(state.value("user").toString())
                   : QStringLiteral("Not connected"),
        state.value("message").toString());
    if (op == QStringLiteral("begin")) {
        status_ = QStringLiteral("Waiting for browser approval…");
        poll_.start();
        const QUrl url(state.value("url").toString());
        if (url.scheme() == QStringLiteral("https") &&
            url.host() == QStringLiteral("www.last.fm")) {
            QDesktopServices::openUrl(url);
        }
    }
    emit changed();
}

void LastFmSettingsSession::ask(const int row) {
    query(row, [](protocol::Client& client) -> Status {
        auto answer =
            client.call("lastfm.status", protocol::Json::object(), std::chrono::seconds{3});
        if (!answer) {
            return {QString::fromStdString(answer.error().message), {}};
        }
        const auto user = answer->value("user", protocol::Json{});
        if (!user.is_string() || !answer->value("enabled", false)) {
            return {QStringLiteral("Not scrobbling"), {}};
        }
        const auto name = QString::fromStdString(user.get<std::string>());
        return {QStringLiteral("Scrobbling as %1%2 · %3 waiting")
                    .arg(name, answer->value("library_only", false)
                                   ? QStringLiteral(", library only")
                                   : QString{})
                    .arg(answer->value("pending", 0)),
                name};
    });
}

void LastFmSettingsSession::useAccount(const int row) {
    if (row < 0 || row >= static_cast<int>(engines_.size()) || work_.desktop_->lastfm_ == nullptr) {
        return;
    }
    setEngineState(row, QStringLiteral("Handing over…"));
    waiting_for_session_.push_back(row);
    work_.desktop_->lastfm_->execute(QStringLiteral("session"));
}

void LastFmSettingsSession::handOver(int row, const QJsonObject& session) {
    const protocol::Json params{
        {"api_key", session.value("api_key").toString().toStdString()},
        {"secret", session.value("secret").toString().toStdString()},
        {"session_key", session.value("session_key").toString().toStdString()},
        {"user", session.value("user").toString().toStdString()},
        {"library_only", library_only_}};
    const auto& engine = engines_[static_cast<std::size_t>(row)];
    QtConcurrent::run([endpoint = engine.endpoint, params]() -> std::expected<QString, QString> {
        auto client = protocol::Client::connect(endpoint);
        if (!client) {
            return std::unexpected(QStringLiteral("Not reachable: %1")
                                       .arg(QString::fromStdString(client.error().message)));
        }
        auto answer = (*client)->call("lastfm.set_session", params);
        if (!answer) {
            return std::unexpected(QStringLiteral("Not handed over: %1")
                                       .arg(QString::fromStdString(answer.error().message)));
        }
        return QString::fromStdString(answer->value("user", std::string{}));
    }).then(this, [this, row](const std::expected<QString, QString>& user) {
        if (user) {
            setEngineState(row, QStringLiteral("Scrobbling as %1").arg(*user),
                           work_.desktop_->lastfm_user_);
        } else {
            setEngineState(row, user.error());
        }
    });
}

QString LastFmSettingsSession::addEngine(const QString& address, const QString& password) {
    const auto endpoint =
        protocol::Endpoint::parse(address.trimmed().toStdString(), password.toStdString());
    if (!endpoint) {
        return QStringLiteral("Not an engine address: %1").arg(address.trimmed());
    }
    engines_.push_back({.name = address.trimmed(),
                        .id = other_engines_ == 0
                                  ? QStringLiteral("lastfm-engine-other")
                                  : QStringLiteral("lastfm-engine-other-%1").arg(other_engines_),
                        .account = {},
                        .endpoint = *endpoint});
    ++other_engines_;
    const auto row = static_cast<int>(engines_.size()) - 1;
    emit engineAdded(row);
    ask(row);
    return {};
}

} // namespace trackknife::bench
