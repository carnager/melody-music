// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/workspace.hpp"

#include "bench/post_back.hpp"
#include "bench/remote_engines.hpp"
#include "bench/settings_keys.hpp"
#include "workspace/workspace_view.hpp"

#include "trackknife/protocol/client.hpp"

#include <QPointer>
#include <QSettings>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <utility>

namespace trackknife::bench {

// Engines find each other: one announcing itself on the network that takes
// the password this computer's engines share is added, as if typed in
// Settings -- unless it was removed there.
void Workspace::findEngines() {
    if (engine_finder_) {
        return;
    }
    const QPointer self{this};
    auto browser = discovery::Browser::start([self](const std::vector<discovery::Found>& found) {
        QMetaObject::invokeMethod(
            self,
            [self, found] {
                if (self) {
                    self->enginesFound(found);
                }
            },
            Qt::QueuedConnection);
    });
    if (browser) {
        engine_finder_ = std::move(*browser);
    }
}

void Workspace::enginesFound(const std::vector<discovery::Found>& found) {
    found_engines_ = found;
    const auto password =
        QSettings{}.value(QLatin1String(SettingsKeys::engine_password_key)).toString().trimmed();
    if (password.isEmpty() || found.empty()) {
        return;
    }
    // This computer's own engine is among them once it is shared: told
    // apart by its id, which it gives when it connects.
    const auto* local = localCatalogue();
    const auto own = local != nullptr ? local->engineId() : QString{};
    if (own.isEmpty()) {
        if (!finding_again_) {
            finding_again_ = true;
            QTimer::singleShot(2'000, this, [this] {
                finding_again_ = false;
                enginesFound(found_engines_);
            });
        }
        return;
    }
    const auto saved = loadRemoteEngines();
    const auto forgotten = forgottenEngines();
    for (const auto& engine : found) {
        const auto named = engine.txt.find("id");
        if (named == engine.txt.end() || named->second.empty()) {
            continue;
        }
        const auto id = QString::fromStdString(named->second);
        const auto address =
            QStringLiteral("%1:%2").arg(QString::fromStdString(engine.address)).arg(engine.port);
        const bool known = std::ranges::any_of(saved, [&](const RemoteEngineSetting& setting) {
            return setting.id == id || setting.address == address;
        });
        if (id == own || known || forgotten.contains(id) || engines_tried_.contains(id)) {
            continue;
        }
        engines_tried_.insert(id);
        RemoteEngineSetting setting{.address = address,
                                    .password = {},
                                    .id = id,
                                    .stream_kbps = -1,
                                    .name = QString::fromStdString(engine.instance)};
        // Asked first, off this thread: one with another password is
        // someone else's, and is left alone.
        const QPointer self{this};
        static_cast<void>(QtConcurrent::run([self, setting = std::move(setting), password] {
            auto endpoint =
                protocol::Endpoint::parse(setting.address.toStdString(), password.toStdString());
            const bool takes = endpoint && protocol::Client::connect(*endpoint).has_value();
            postBack(self, [self, setting, takes] {
                if (takes) {
                    self->addFoundEngine(setting);
                }
            });
        }));
    }
}

void Workspace::addFoundEngine(const RemoteEngineSetting& setting) {
    auto engines = loadRemoteEngines();
    if (std::ranges::any_of(engines, [&setting](const RemoteEngineSetting& other) {
            return other.address == setting.address || other.id == setting.id;
        })) {
        return;
    }
    engines.push_back(setting);
    saveRemoteEngines(engines);
    syncRemoteEngines();
    view_->showMessage(tr("Found %1 on the network").arg(setting.label()), 8'000);
}

} // namespace trackknife::bench
