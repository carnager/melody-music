// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "workspace/scrobbling_settings.hpp"

#include <QJsonObject>
#include <QString>
#include <QTimer>

namespace trackknife::bench {

class Workspace;

// The Last.fm page: signing in once -- the API key and shared
// secret pasted, access approved in the browser while this waits for it --
// and the account handed to each engine so it scrobbles what it plays.
// Account actions take effect at once. The window's Last.fm page draws it.
class LastFmSettingsSession final : public ScrobblingSettings {
    Q_OBJECT

  public:
    explicit LastFmSettingsSession(Workspace& work, QObject* parent = nullptr);

    // The draft credentials.
    [[nodiscard]] QString key() const { return key_; }
    [[nodiscard]] QString secret() const { return secret_; }
    void setKey(const QString& key);
    void setSecret(const QString& secret);

    // What is shown.
    [[nodiscard]] bool credentialsSaved() const { return credentials_saved_; }
    [[nodiscard]] QString connectText() const;
    [[nodiscard]] bool canConnect() const { return !waiting_ && !request_pending_; }
    [[nodiscard]] bool waiting() const { return waiting_; }
    [[nodiscard]] bool connected() const { return connected_; }
    [[nodiscard]] QString status() const { return status_; }
    // The engine already scrobbles as this account: handing it over again
    // would do nothing.
    [[nodiscard]] bool inUse(int row) const;

    // What the user does.
    void connectAccount();
    void stopWaiting();
    void disconnectAccount();
    // Kept here for engines handed the account later; every engine listed
    // and reached is told at once.
    void setLibraryOnly(bool on);
    void useAccount(int row) override;
    // Another engine, by address and password; the error, if it is not one.
    [[nodiscard]] QString addEngine(const QString& address, const QString& password);

  signals:
    void engineAdded(int row);

  private:
    friend class BenchMainWindowTest;

    void send(const QString& op, const QStringList& args = {});
    void setWaiting(bool active);
    void received(const QString& op, const QJsonObject& state, const QString& error);
    void ask(int row);
    void handOver(int row, const QJsonObject& session);

    Workspace& work_;
    QString key_;
    QString secret_;
    bool credentials_saved_{false};
    bool waiting_{false};
    bool request_pending_{false};
    bool connected_{false};
    QString status_;
    std::vector<int> waiting_for_session_;
    int other_engines_{0};
    QTimer poll_;
    QTimer deadline_;
    QTimer refresh_;
};

} // namespace trackknife::bench
