// SPDX-License-Identifier: GPL-3.0-only

#include "bench/remote_engines.hpp"

#include "bench/settings_keys.hpp"

#include <QSettings>

namespace trackknife::bench {
namespace {

constexpr auto array_key = "engines/remote";
constexpr auto forgotten_key = "engines/forgotten";

[[nodiscard]] QString text(const QSettings& settings, const char* key) {
    return settings.value(QLatin1String(key), QString{}).toString().trimmed();
}

} // namespace

QString typedEngineAddress(const QString& typed) {
    auto address = typed.trimmed();
    if (address.isEmpty() || address.contains(QLatin1Char(' ')) ||
        address.startsWith(QLatin1Char(':'))) {
        return {};
    }
    // An engine's port, when none is said.
    if (const auto colon = address.lastIndexOf(QLatin1Char(':')); colon < 0) {
        address += QStringLiteral(":6600");
    } else {
        bool number = false;
        const auto port = address.mid(colon + 1).toInt(&number);
        if (!number || port < 1 || port > 65535) {
            return {};
        }
    }
    return address;
}

QString sharedEnginePassword() { return text(QSettings{}, SettingsKeys::engine_password_key); }

QString RemoteEngineSetting::label() const { return name.isEmpty() ? address : name; }

std::vector<RemoteEngineSetting> loadRemoteEngines() {
    QSettings settings;
    std::vector<RemoteEngineSetting> engines;
    const auto count = settings.beginReadArray(QLatin1String(array_key));
    engines.reserve(static_cast<std::size_t>(count));
    for (int index = 0; index < count; ++index) {
        settings.setArrayIndex(index);
        RemoteEngineSetting engine{.address = settings.value("address").toString().trimmed(),
                                   .id = settings.value("id").toString().trimmed(),
                                   .name = settings.value("name").toString().trimmed()};
        if (!engine.address.isEmpty()) {
            engines.push_back(std::move(engine));
        }
    }
    settings.endArray();
    return engines;
}

void saveRemoteEngines(const std::vector<RemoteEngineSetting>& engines) {
    QSettings settings;
    settings.remove(QLatin1String(array_key));
    settings.beginWriteArray(QLatin1String(array_key), static_cast<int>(engines.size()));
    for (int index = 0; index < static_cast<int>(engines.size()); ++index) {
        const auto& engine = engines[static_cast<std::size_t>(index)];
        settings.setArrayIndex(index);
        settings.setValue("address", engine.address);
        settings.setValue("id", engine.id);
        settings.setValue("name", engine.name);
    }
    settings.endArray();
}

void rememberEngineId(const QString& address, const QString& id) {
    auto engines = loadRemoteEngines();
    bool changed = false;
    for (auto& engine : engines) {
        if (engine.address == address && engine.id != id) {
            engine.id = id;
            changed = true;
        }
    }
    if (changed) {
        saveRemoteEngines(engines);
    }
}

void rememberEngineName(const QString& address, const QString& name) {
    if (name.isEmpty()) {
        return;
    }
    auto engines = loadRemoteEngines();
    bool changed = false;
    for (auto& engine : engines) {
        if (engine.address == address && engine.name != name) {
            engine.name = name;
            changed = true;
        }
    }
    if (changed) {
        saveRemoteEngines(engines);
    }
}

QStringList forgottenEngines() {
    return QSettings{}.value(QLatin1String(forgotten_key)).toStringList();
}

void saveForgottenEngines(const QStringList& ids) {
    QSettings settings;
    if (ids.isEmpty()) {
        settings.remove(QLatin1String(forgotten_key));
    } else {
        settings.setValue(QLatin1String(forgotten_key), ids);
    }
}

} // namespace trackknife::bench
