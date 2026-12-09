// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/discovery/mdns.hpp"

#include <QObject>
#include <QString>
#include <QTimer>

#include <chrono>
#include <functional>
#include <memory>
#include <vector>

namespace trackknife::bench {

// Melody's first start: the engines on this network, found as they answer,
// the one that holds the library chosen among them -- or this computer's
// -- and the password they share. Said plainly when none can be found:
// multicast DNS blocked, or nothing running; one is then added by its
// address. The rest are added as they are found (Workspace::findEngines).
class SetupSession final : public QObject {
    Q_OBJECT

  public:
    struct Found {
        QString label;
        QString address;
        QString id;
        QString name;
    };

    // `browse`: looks on the network; a test tells it what is found. Quiet
    // for `quiet_after`, nothing answers.
    explicit SetupSession(bool browse = true,
                          std::chrono::milliseconds quiet_after = std::chrono::seconds{8},
                          QObject* parent = nullptr);
    ~SetupSession() override;
    SetupSession(const SetupSession&) = delete;
    SetupSession& operator=(const SetupSession&) = delete;

    // Nothing is set up yet: no password, no engine elsewhere, and the
    // first start was not passed over.
    [[nodiscard]] static bool wanted();
    // Passed over: not asked again; Settings › Engines has it all.
    static void passOver();

    [[nodiscard]] const std::vector<Found>& found() const { return found_; }
    void take(const std::vector<discovery::Found>& found);
    // One typed: HOST or HOST:PORT. False when it is neither.
    bool addAddress(const QString& typed);
    // Why there is nothing to choose, when there is not.
    [[nodiscard]] QString warning() const;
    // What to call an engine found or typed, by its address.
    [[nodiscard]] QString labelOf(const QString& address) const;
    // Whether the engine at `address` takes `password`, asked off this
    // thread: `done` with what is wrong, nothing when it does.
    void check(const QString& address, const QString& password,
               std::function<void(const QString&)> done);

    // Written: the password, the engine holding the library -- an address
    // found or typed, or "local" -- and that the first start is done.
    void save(const QString& password, const QString& library) const;

  signals:
    void changed();

  private:
    std::vector<Found> found_;
    std::vector<Found> typed_;
    QString discovery_error_;
    bool quiet_{false};
    QTimer quiet_timer_;
    std::unique_ptr<discovery::Browser> browser_;
};

} // namespace trackknife::bench
