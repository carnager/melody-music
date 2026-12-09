// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/protocol/client.hpp"

#include <QObject>
#include <QString>

#include <vector>

namespace trackknife::bench {

class Workspace;

// The ListenBrainz part of the Scrobbling page: a server -- listenbrainz.org,
// or one at home speaking its API -- and a user token, kept here and handed
// to each engine so it submits what it plays. The engine checks the token
// with the server as it takes it. The window's Scrobbling page draws it.
class ListenBrainzSettingsSession final : public QObject {
    Q_OBJECT

  public:
    // An engine the account can be handed to.
    struct Engine {
        QString name;
        // What its row is called, for finding it: listenbrainz-engine-local, ...
        QString id;
        QString state{QStringLiteral("Asking…")};
        // The account it submits as: user at server; empty for none.
        QString account;
        protocol::Endpoint endpoint;
    };

    static constexpr auto default_server = "https://api.listenbrainz.org";

    explicit ListenBrainzSettingsSession(Workspace& work, QObject* parent = nullptr);

    // The account as typed; kept on this computer as it is.
    [[nodiscard]] QString server() const { return server_; }
    [[nodiscard]] QString token() const { return token_; }
    void setServer(const QString& server);
    void setToken(const QString& token);
    // Only tracks in the playing engine's library are submitted.
    [[nodiscard]] bool libraryOnly() const { return library_only_; }
    [[nodiscard]] const std::vector<Engine>& engines() const { return engines_; }
    // There is a token to hand over.
    [[nodiscard]] bool canUse() const { return !token_.trimmed().isEmpty(); }

    // Hands the account to the engine in `row`; it checks the token first.
    void useAccount(int row);
    // The engine in `row` forgets its account, and its unsent listens.
    void stopUsing(int row);
    // Told to every engine listed that has an account.
    void setLibraryOnly(bool on);

  signals:
    void changed();
    void enginesChanged();

  private:
    void ask(int row);
    void call(int row, const char* method, protocol::Json params, const QString& doing);
    void setEngineState(const QString& id, const QString& state, const QString& account);

    Workspace& work_;
    QString server_;
    QString token_;
    bool library_only_{false};
    std::vector<Engine> engines_;
};

} // namespace trackknife::bench
