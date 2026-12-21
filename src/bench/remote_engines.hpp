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
    // The id the engine gave when last reached; empty until then.
    QString id;
    // The name it goes by, as it said when last reached or found;
    // empty until then.
    QString name{};

    // What to call it: its name, else its address.
    [[nodiscard]] QString label() const;

    friend bool operator==(const RemoteEngineSetting&, const RemoteEngineSetting&) = default;
};

// A manually entered engine address with its default port, or empty on invalid input.
[[nodiscard]] QString typedEngineAddress(const QString& typed);

// The password every engine shares: this computer's engine's.
[[nodiscard]] QString sharedEnginePassword();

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
