// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/listenbrainz_settings_session.hpp"

#include <QSettings>

namespace trackknife::bench {
namespace {

const QString server_key = QStringLiteral("listenbrainz/server");
const QString token_key = QStringLiteral("listenbrainz/token");
const QString library_only_key = QStringLiteral("listenbrainz/library-only");

} // namespace

ListenBrainzSettingsSession::ListenBrainzSettingsSession(Workspace& work, QObject* parent)
    : ScrobblingSettings(work, QStringLiteral("listenbrainz-engine"), parent) {
    const QSettings settings;
    server_ = settings.value(server_key, QString::fromLatin1(default_server)).toString();
    token_ = settings.value(token_key).toString();
    library_only_ = settings.value(library_only_key, false).toBool();
    for (int row = 0; row < static_cast<int>(engines_.size()); ++row) {
        call(row, "listenbrainz.status");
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
