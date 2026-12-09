// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/setup_session.hpp"

#include "bench/post_back.hpp"
#include "bench/remote_engines.hpp"
#include "bench/settings_keys.hpp"

#include <QPointer>
#include <QSettings>
#include <QtConcurrent/QtConcurrentRun>

#include "trackknife/protocol/client.hpp"

#include <algorithm>
#include <utility>

namespace trackknife::bench {
namespace {

constexpr auto done_key = "setup/done";

} // namespace

SetupSession::SetupSession(const bool browse, const std::chrono::milliseconds quiet_after,
                           QObject* parent)
    : QObject(parent) {
    // Long enough, by default, for every engine on a network to answer a
    // question asked twice.
    quiet_timer_.setSingleShot(true);
    quiet_timer_.setInterval(quiet_after);
    connect(&quiet_timer_, &QTimer::timeout, this, [this] {
        quiet_ = true;
        emit changed();
    });
    quiet_timer_.start();
    if (!browse) {
        return;
    }
    const QPointer self{this};
    auto browser = discovery::Browser::start([self](const std::vector<discovery::Found>& found) {
        QMetaObject::invokeMethod(
            self,
            [self, found] {
                if (self) {
                    self->take(found);
                }
            },
            Qt::QueuedConnection);
    });
    if (browser) {
        browser_ = std::move(*browser);
    } else {
        discovery_error_ = QString::fromStdString(browser.error().message);
    }
}

SetupSession::~SetupSession() = default;

bool SetupSession::wanted() {
    const QSettings settings;
    return !settings.value(QLatin1String(done_key), false).toBool() &&
           settings.value(QLatin1String(SettingsKeys::engine_password_key))
               .toString()
               .trimmed()
               .isEmpty() &&
           loadRemoteEngines().empty();
}

void SetupSession::passOver() { QSettings{}.setValue(QLatin1String(done_key), true); }

void SetupSession::take(const std::vector<discovery::Found>& found) {
    found_.clear();
    for (const auto& engine : found) {
        const auto id = engine.txt.find("id");
        found_.push_back(
            Found{.label = QString::fromStdString(engine.instance),
                  .address = QStringLiteral("%1:%2")
                                 .arg(QString::fromStdString(engine.address))
                                 .arg(engine.port),
                  .id = id != engine.txt.end() ? QString::fromStdString(id->second) : QString{},
                  .name = QString::fromStdString(engine.instance)});
    }
    for (const auto& typed : typed_) {
        if (std::ranges::none_of(
                found_, [&typed](const Found& other) { return other.address == typed.address; })) {
            found_.push_back(typed);
        }
    }
    emit changed();
}

bool SetupSession::addAddress(const QString& typed) {
    auto address = typed.trimmed();
    if (address.isEmpty() || address.contains(QLatin1Char(' ')) ||
        address.startsWith(QLatin1Char(':'))) {
        return false;
    }
    // An engine's port, when none is said.
    if (const auto colon = address.lastIndexOf(QLatin1Char(':')); colon < 0) {
        address += QStringLiteral(":6600");
    } else {
        bool number = false;
        const auto port = address.mid(colon + 1).toInt(&number);
        if (!number || port < 1 || port > 65535) {
            return false;
        }
    }
    if (std::ranges::none_of(typed_,
                             [&address](const Found& other) { return other.address == address; })) {
        typed_.push_back(Found{.label = address, .address = address, .id = {}, .name = {}});
    }
    if (std::ranges::none_of(found_,
                             [&address](const Found& other) { return other.address == address; })) {
        found_.push_back(typed_.back());
    }
    emit changed();
    return true;
}

QString SetupSession::warning() const {
    if (!discovery_error_.isEmpty()) {
        return tr("Engines on this network cannot be looked for here (%1). Add one by its "
                  "address, or start with this computer alone.")
            .arg(discovery_error_);
    }
    if (quiet_ && found_.empty()) {
        return tr("No engine has answered on this network. If one runs on another machine, "
                  "something between them may block multicast DNS (UDP port 5353): add it by its "
                  "address. Without one, Melody uses this computer's engine.");
    }
    return {};
}

QString SetupSession::labelOf(const QString& address) const {
    const auto found = std::ranges::find(found_, address, &Found::address);
    return found != found_.end() && !found->name.isEmpty() ? found->name : address;
}

void SetupSession::check(const QString& address, const QString& password,
                         std::function<void(const QString&)> done) {
    const QPointer self{this};
    static_cast<void>(QtConcurrent::run(
        [self, address, password, label = labelOf(address), done = std::move(done)] {
            QString problem;
            if (auto endpoint =
                    protocol::Endpoint::parse(address.toStdString(), password.toStdString());
                !endpoint) {
                problem = tr("%1 is no engine's address").arg(address);
            } else if (auto client = protocol::Client::connect(*endpoint); !client) {
                problem = client.error().code == core::ErrorCode::unauthorized
                              ? tr("%1 did not take this password").arg(label)
                              : tr("%1 did not answer: %2")
                                    .arg(label, QString::fromStdString(client.error().message));
            }
            postBack(self, [done, problem] { done(problem); });
        }));
}

void SetupSession::save(const QString& password, const QString& library) const {
    QSettings settings;
    settings.setValue(QLatin1String(SettingsKeys::engine_password_key), password.trimmed());
    const auto chosen = std::ranges::find(found_, library, &Found::address);
    if (library != QLatin1String(SettingsKeys::library_engine_local) && chosen != found_.end()) {
        auto engines = loadRemoteEngines();
        if (std::ranges::none_of(engines, [&library](const RemoteEngineSetting& other) {
                return other.address == library;
            })) {
            engines.push_back(RemoteEngineSetting{.address = chosen->address,
                                                  .password = {},
                                                  .id = chosen->id,
                                                  .stream_kbps = -1,
                                                  .name = chosen->name});
            saveRemoteEngines(engines);
        }
        settings.setValue(QLatin1String(SettingsKeys::library_engine_key), library);
    } else {
        settings.setValue(QLatin1String(SettingsKeys::library_engine_key),
                          QLatin1String(SettingsKeys::library_engine_local));
    }
    settings.setValue(QLatin1String(done_key), true);
}

} // namespace trackknife::bench
