// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include <QString>
#include <QStringList>

#include <vector>

namespace trackknife::bench {

// An engine elsewhere that this window connects to, as Settings
// keep it. There may be several; the first is the one this computer's
// engine offers its speakers to ("play for").
struct RemoteEngineSetting final {
    // HOST:PORT, or a socket path.
    QString address;
    // Empty: this computer's engine's password, the usual case.
    QString password;
    // The id the engine gave when last reached; empty until then.
    QString id;
    // What it streams to this computer's speakers, whatever the
    // route: kbps of Opus, 0 the original files, -1 by the route.
    int stream_kbps{-1};
    // The name it goes by, as it said when last reached or found;
    // empty until then.
    QString name{};

    // What to call it: its name, else its address.
    [[nodiscard]] QString label() const;
    // The password to use: its own, or this computer's engine's.
    [[nodiscard]] QString effectivePassword() const;

    friend bool operator==(const RemoteEngineSetting&, const RemoteEngineSetting&) = default;
};

// The engines configured, in order.
[[nodiscard]] std::vector<RemoteEngineSetting> loadRemoteEngines();
void saveRemoteEngines(const std::vector<RemoteEngineSetting>& engines);
// Keeps the id an engine gave, found by its address.
void rememberEngineId(const QString& address, const QString& id);
// And the name it goes by.
void rememberEngineName(const QString& address, const QString& name);
// Engines removed in Settings, by id: one found on the network again is not
// added again by itself.
[[nodiscard]] QStringList forgottenEngines();
void saveForgottenEngines(const QStringList& ids);

} // namespace trackknife::bench
