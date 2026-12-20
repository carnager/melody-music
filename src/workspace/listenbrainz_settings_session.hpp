// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "workspace/scrobbling_settings.hpp"

#include <QString>

namespace trackknife::bench {

class Workspace;

// The ListenBrainz part of the Scrobbling page: a server -- listenbrainz.org,
// or one at home speaking its API -- and a user token, kept here and handed
// to each engine so it submits what it plays. The engine checks the token
// with the server as it takes it. The window's Scrobbling page draws it.
class ListenBrainzSettingsSession final : public ScrobblingSettings {
    Q_OBJECT

  public:
    static constexpr auto default_server = "https://api.listenbrainz.org";

    explicit ListenBrainzSettingsSession(Workspace& work, QObject* parent = nullptr);

    // The account as typed; kept on this computer as it is.
    [[nodiscard]] QString server() const { return server_; }
    [[nodiscard]] QString token() const { return token_; }
    void setServer(const QString& server);
    void setToken(const QString& token);
    // There is a token to hand over.
    [[nodiscard]] bool canUse() const { return !token_.trimmed().isEmpty(); }

    // Hands the account to the engine in `row`; it checks the token first.
    void useAccount(int row) override;
    // The engine in `row` forgets its account, and its unsent listens.
    void stopUsing(int row);
    // Told to every engine listed that has an account.
    void setLibraryOnly(bool on);

  private:
    static Status described(const protocol::Json& status);
    void call(int row, const char* method, protocol::Json params, const QString& doing);

    QString server_;
    QString token_;
};

} // namespace trackknife::bench
