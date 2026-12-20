// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/protocol/client.hpp"

#include <QFutureWatcher>
#include <QObject>
#include <QString>

#include <optional>
#include <vector>

namespace trackknife::bench {

class Workspace;

// Engines submit the listens they play. Each service has its own account
// on each engine. Rows can only be appended while the page is open, so a
// reply can always address the row that asked for it.
class ScrobblingSettings : public QObject {
    Q_OBJECT

    struct Status {
        QString text;
        std::optional<QString> account;
    };

  public:
    struct Engine {
        QString name;
        QString id;
        QString state{QStringLiteral("Asking…")};
        QString account;
        protocol::Endpoint endpoint;
        QFutureWatcher<Status>* reply{nullptr};
    };

    [[nodiscard]] const std::vector<Engine>& engines() const { return engines_; }
    [[nodiscard]] bool libraryOnly() const { return library_only_; }

    virtual void useAccount(int row) = 0;

  signals:
    void changed();
    void enginesChanged();

  protected:
    ScrobblingSettings(Workspace& work, const QString& prefix, QObject* parent);

    void call(int row, std::string method, protocol::Json params = protocol::Json::object(),
              const QString& doing = {});
    // A progress update leaves the last known account alone.
    void setEngineState(int row, const QString& text,
                        std::optional<QString> account = std::nullopt);

    std::vector<Engine> engines_;
    bool library_only_{false};

  private:
    static Status described(const protocol::Json& status, bool lastfm);
    static Status request(const protocol::Endpoint& endpoint, const std::string& method,
                          protocol::Json params);
};

} // namespace trackknife::bench
