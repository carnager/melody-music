// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/plugins.hpp"

#include "bench/settings_keys.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <utility>

#ifdef Q_OS_UNIX
#include <csignal>
#include <unistd.h>
#endif

namespace trackknife::bench {
namespace {

constexpr int manifest_schema = 1;
constexpr int input_schema = 1;
// A trigger runs at most a week apart, and for at most six hours
// -- a whole library converted.
constexpr int max_trigger_minutes = 7 * 24 * 60;
constexpr int max_trigger_seconds = 6 * 3600;

[[nodiscard]] QString text(const std::string& value) { return QString::fromUtf8(value); }

// The longest of `roots` holding `path`, on a component boundary.
[[nodiscard]] std::string musicFolderOf(const std::string& path,
                                        const std::vector<std::string>& roots) {
    std::string found;
    for (auto root : roots) {
        while (root.size() > 1U && root.ends_with('/')) {
            root.pop_back();
        }
        const bool holds = root == "/" || path == root || path.starts_with(root + '/');
        if (holds && root.size() > found.size()) {
            found = root;
        }
    }
    return found;
}

[[nodiscard]] std::string relativeTo(const std::string& path, const std::string& root) {
    if (root.empty() || path.size() < root.size()) {
        return {};
    }
    if (path == root) {
        return {};
    }
    return root == "/" ? path.substr(1U) : path.substr(root.size() + 1U);
}

[[nodiscard]] std::string parentOf(const std::string& path) {
    const auto slash = path.find_last_of('/');
    return slash == std::string::npos ? std::string{} : path.substr(0U, slash == 0U ? 1U : slash);
}

// The folder every one of `paths` is in.
[[nodiscard]] std::string commonFolder(const std::vector<std::string>& folders) {
    if (folders.empty()) {
        return {};
    }
    auto common = folders.front();
    for (const auto& folder : folders) {
        while (!common.empty() && folder != common && !folder.starts_with(common + '/')) {
            common = parentOf(common);
        }
    }
    return common;
}

// Each setting read with its every key, or why one cannot be.
// A plugin's triggers, each key checked.
[[nodiscard]] std::optional<QString> readTriggers(const QJsonArray& entries, Plugin& plugin) {
    static const QStringList keys{QStringLiteral("id"),     QStringLiteral("label"),
                                  QStringLiteral("on"),     QStringLiteral("every"),
                                  QStringLiteral("run"),    QStringLiteral("result"),
                                  QStringLiteral("timeout")};
    static const std::array whens{PluginTrigger::When::albums_added,
                                  PluginTrigger::When::library_changed, PluginTrigger::When::every,
                                  PluginTrigger::When::start, PluginTrigger::When::hand};
    for (const auto& value : entries) {
        if (!value.isObject()) {
            return QStringLiteral("a trigger is not an object");
        }
        const auto entry = value.toObject();
        for (const auto& key : entry.keys()) {
            if (!keys.contains(key)) {
                return QStringLiteral("a trigger has an unknown key \"%1\"").arg(key);
            }
        }
        PluginTrigger trigger;
        trigger.id = entry.value(QStringLiteral("id")).toString().trimmed();
        if (trigger.id.isEmpty()) {
            return QStringLiteral("a trigger needs an id");
        }
        if (std::ranges::any_of(plugin.triggers,
                                [&trigger](const auto& other) { return other.id == trigger.id; })) {
            return QStringLiteral("trigger \"%1\" is there twice").arg(trigger.id);
        }
        trigger.label = entry.value(QStringLiteral("label")).toString().trimmed();
        // One word, or a list of them.
        auto on = entry.value(QStringLiteral("on"));
        const auto words = on.isString() ? QJsonArray{on} : on.toArray();
        for (const auto& word : words) {
            const auto found = std::ranges::find(whens, word.toString(), pluginTriggerWhenName);
            if (found == whens.end()) {
                return QStringLiteral("trigger \"%1\": \"on\" is albums-added, library-changed, "
                                      "every, start or hand")
                    .arg(trigger.id);
            }
            if (!std::ranges::contains(trigger.on, *found)) {
                trigger.on.push_back(*found);
            }
        }
        if (trigger.on.empty()) {
            return QStringLiteral("trigger \"%1\" says nothing it runs on").arg(trigger.id);
        }
        const bool every = std::ranges::contains(trigger.on, PluginTrigger::When::every);
        const auto interval = entry.value(QStringLiteral("every"));
        if (every != !interval.isUndefined()) {
            return QStringLiteral("trigger \"%1\": \"every\" is given when it runs on every, "
                                  "and only then")
                .arg(trigger.id);
        }
        if (every && interval.isString()) {
            trigger.every_setting = interval.toString();
            if (!std::ranges::contains(plugin.settings, trigger.every_setting,
                                       &PluginSetting::key)) {
                return QStringLiteral("trigger \"%1\": \"every\" names no setting of the plugin")
                    .arg(trigger.id);
            }
        } else if (every) {
            trigger.every_minutes = interval.toInt(0);
            if (trigger.every_minutes < 1 || trigger.every_minutes > max_trigger_minutes) {
                return QStringLiteral("trigger \"%1\": \"every\" is 1 to %2 minutes, or a "
                                      "setting's key")
                    .arg(trigger.id)
                    .arg(max_trigger_minutes);
            }
        }
        if (std::ranges::contains(trigger.on, PluginTrigger::When::hand) &&
            trigger.label.isEmpty()) {
            return QStringLiteral("trigger \"%1\" runs by hand and needs a label").arg(trigger.id);
        }
        for (const auto& word : entry.value(QStringLiteral("run")).toArray()) {
            if (!word.isString() || word.toString().isEmpty()) {
                return QStringLiteral("trigger \"%1\": \"run\" is a list of words").arg(trigger.id);
            }
            trigger.run.push_back(word.toString());
        }
        if (trigger.run.isEmpty()) {
            return QStringLiteral("trigger \"%1\" has nothing to run").arg(trigger.id);
        }
        const auto result = entry.value(QStringLiteral("result")).toString(QStringLiteral("none"));
        if (!QStringList{QStringLiteral("none"), QStringLiteral("notify"), QStringLiteral("copy"),
                         QStringLiteral("notify-and-copy")}
                 .contains(result)) {
            return QStringLiteral(
                       "trigger \"%1\": \"result\" is none, notify, copy or notify-and-copy")
                .arg(trigger.id);
        }
        trigger.notify = result.startsWith(QStringLiteral("notify"));
        trigger.copy = result.endsWith(QStringLiteral("copy"));
        if (entry.contains(QStringLiteral("timeout"))) {
            const auto seconds = entry.value(QStringLiteral("timeout")).toInt(0);
            if (seconds < 1 || seconds > max_trigger_seconds) {
                return QStringLiteral("trigger \"%1\": \"timeout\" is 1 to %2 seconds")
                    .arg(trigger.id)
                    .arg(max_trigger_seconds);
            }
            trigger.timeout_seconds = seconds;
        }
        plugin.triggers.push_back(std::move(trigger));
    }
    return std::nullopt;
}

// A plugin's status entries, each key checked; after its panels
// and settings, which they may name.
[[nodiscard]] std::optional<QString> readStatuses(const QJsonValue& listed, Plugin& plugin) {
    if (listed.isUndefined()) {
        return std::nullopt;
    }
    if (!listed.isArray()) {
        return QStringLiteral("\"status\" is a list");
    }
    static const QStringList keys{QStringLiteral("id"), QStringLiteral("run"),
                                  QStringLiteral("every"), QStringLiteral("panel"),
                                  QStringLiteral("timeout")};
    for (const auto& value : listed.toArray()) {
        if (!value.isObject()) {
            return QStringLiteral("a status is not an object");
        }
        const auto entry = value.toObject();
        for (const auto& key : entry.keys()) {
            if (!keys.contains(key)) {
                return QStringLiteral("a status has an unknown key \"%1\"").arg(key);
            }
        }
        PluginStatus status;
        status.id = entry.value(QStringLiteral("id")).toString().trimmed();
        if (status.id.isEmpty()) {
            return QStringLiteral("a status needs an id");
        }
        if (std::ranges::contains(plugin.statuses, status.id, &PluginStatus::id)) {
            return QStringLiteral("status \"%1\" is there twice").arg(status.id);
        }
        for (const auto& word : entry.value(QStringLiteral("run")).toArray()) {
            if (!word.isString() || word.toString().isEmpty()) {
                return QStringLiteral("status \"%1\": \"run\" is a list of words").arg(status.id);
            }
            status.run.push_back(word.toString());
        }
        if (status.run.isEmpty()) {
            return QStringLiteral("status \"%1\" has nothing to run").arg(status.id);
        }
        const auto interval = entry.value(QStringLiteral("every"));
        if (interval.isString()) {
            status.every_setting = interval.toString();
            if (!std::ranges::contains(plugin.settings, status.every_setting,
                                       &PluginSetting::key)) {
                return QStringLiteral("status \"%1\": \"every\" names no setting of the plugin")
                    .arg(status.id);
            }
        } else if (!interval.isUndefined()) {
            status.every_minutes = interval.toInt(0);
            if (status.every_minutes < 1 || status.every_minutes > max_trigger_minutes) {
                return QStringLiteral("status \"%1\": \"every\" is 1 to %2 minutes, or a "
                                      "setting's key")
                    .arg(status.id)
                    .arg(max_trigger_minutes);
            }
        }
        if (entry.contains(QStringLiteral("panel"))) {
            status.panel = entry.value(QStringLiteral("panel")).toString();
            if (!std::ranges::contains(plugin.panels, status.panel, &PluginPanel::id)) {
                return QStringLiteral("status \"%1\": \"panel\" names no panel of the plugin")
                    .arg(status.id);
            }
        }
        if (entry.contains(QStringLiteral("timeout"))) {
            const auto seconds = entry.value(QStringLiteral("timeout")).toInt(0);
            if (seconds < 1 || seconds > 120) {
                return QStringLiteral("status \"%1\": \"timeout\" is 1 to 120 seconds")
                    .arg(status.id);
            }
            status.timeout_seconds = seconds;
        }
        plugin.statuses.push_back(std::move(status));
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<int> wholeInt(const QJsonValue& value) {
    if (!value.isDouble()) {
        return std::nullopt;
    }
    const auto number = value.toDouble();
    if (!std::isfinite(number) || number != std::floor(number) ||
        number < static_cast<double>(std::numeric_limits<int>::min()) ||
        number > static_cast<double>(std::numeric_limits<int>::max())) {
        return std::nullopt;
    }
    return static_cast<int>(number);
}

[[nodiscard]] std::optional<QString> readSettings(const QJsonArray& listed,
                                                  std::vector<PluginSetting>& settings) {
    static const QStringList setting_keys{QStringLiteral("key"),      QStringLiteral("label"),
                                          QStringLiteral("kind"),     QStringLiteral("default"),
                                          QStringLiteral("choices"),  QStringLiteral("help"),
                                          QStringLiteral("requires"), QStringLiteral("link"),
                                          QStringLiteral("min"),      QStringLiteral("max")};
    static const QRegularExpression key_shape{QStringLiteral("^[a-z0-9][a-z0-9_-]*$")};
    for (const auto& value : listed) {
        if (!value.isObject()) {
            return QStringLiteral("a setting is not an object");
        }
        const auto entry = value.toObject();
        for (const auto& key : entry.keys()) {
            if (!setting_keys.contains(key)) {
                return QStringLiteral("a setting has an unknown key \"%1\"").arg(key);
            }
        }
        PluginSetting setting;
        setting.key = entry.value(QStringLiteral("key")).toString();
        setting.label = entry.value(QStringLiteral("label")).toString().trimmed();
        setting.help = entry.value(QStringLiteral("help")).toString().trimmed();
        if (!key_shape.match(setting.key).hasMatch() || setting.label.isEmpty()) {
            return QStringLiteral("a setting needs a key of a-z, 0-9, - and _, and a label");
        }
        if (std::ranges::any_of(settings,
                                [&](const auto& known) { return known.key == setting.key; })) {
            return QStringLiteral("setting \"%1\" is there twice").arg(setting.key);
        }
        const auto kind = entry.value(QStringLiteral("kind")).toString(QStringLiteral("text"));
        const auto given = entry.value(QStringLiteral("default"));
        const bool has_default = entry.contains(QStringLiteral("default"));
        const auto wrong = [&setting](const char* why) {
            return QStringLiteral("setting \"%1\": %2").arg(setting.key, QLatin1String(why));
        };
        if (kind == QStringLiteral("text")) {
            setting.kind = PluginSetting::Kind::text;
            if (has_default && !given.isString()) {
                return wrong("its default is text");
            }
            setting.fallback = given.toString();
        } else if (kind == QStringLiteral("multiline")) {
            setting.kind = PluginSetting::Kind::multiline;
            if (has_default && !given.isString()) {
                return wrong("its default is text");
            }
            setting.fallback = given.toString();
        } else if (kind == QStringLiteral("folder")) {
            setting.kind = PluginSetting::Kind::folder;
            if (has_default && !given.isString()) {
                return wrong("its default is a folder path");
            }
            setting.fallback = given.toString();
        } else if (kind == QStringLiteral("secret")) {
            setting.kind = PluginSetting::Kind::secret;
            if (has_default) {
                return wrong("a secret has no default");
            }
            setting.fallback = QString{};
        } else if (kind == QStringLiteral("toggle")) {
            setting.kind = PluginSetting::Kind::toggle;
            if (has_default && !given.isBool()) {
                return wrong("its default is true or false");
            }
            setting.fallback = given.toBool(false);
        } else if (kind == QStringLiteral("choice")) {
            setting.kind = PluginSetting::Kind::choice;
            for (const auto& choice : entry.value(QStringLiteral("choices")).toArray()) {
                if (!choice.isString() || choice.toString().isEmpty()) {
                    return wrong("its choices are text");
                }
                setting.choices.push_back(choice.toString());
            }
            if (setting.choices.isEmpty()) {
                return wrong("a choice needs its choices");
            }
            if (has_default && !setting.choices.contains(given.toString())) {
                return wrong("its default is one of its choices");
            }
            setting.fallback = has_default ? given.toString() : setting.choices.front();
        } else if (kind == QStringLiteral("number")) {
            setting.kind = PluginSetting::Kind::number;
            if (entry.contains(QStringLiteral("min"))) {
                setting.min = wholeInt(entry.value(QStringLiteral("min")));
                if (!setting.min) {
                    return wrong("\"min\" is a whole number");
                }
            }
            if (entry.contains(QStringLiteral("max"))) {
                setting.max = wholeInt(entry.value(QStringLiteral("max")));
                if (!setting.max) {
                    return wrong("\"max\" is a whole number");
                }
            }
            if (setting.min && setting.max && *setting.min > *setting.max) {
                return wrong("\"min\" is at most \"max\"");
            }
            int fallback = 0;
            if (setting.min && fallback < *setting.min) {
                fallback = *setting.min;
            }
            if (setting.max && fallback > *setting.max) {
                fallback = *setting.max;
            }
            if (has_default) {
                const auto parsed = wholeInt(given);
                if (!parsed) {
                    return wrong("its default is a whole number");
                }
                if ((setting.min && *parsed < *setting.min) ||
                    (setting.max && *parsed > *setting.max)) {
                    return wrong("its default is within its min and max");
                }
                fallback = *parsed;
            }
            setting.fallback = fallback;
        } else {
            return wrong("\"kind\" is text, multiline, secret, toggle, choice, number or folder");
        }
        if (setting.kind != PluginSetting::Kind::choice &&
            entry.contains(QStringLiteral("choices"))) {
            return wrong("only a choice has choices");
        }
        if (setting.kind != PluginSetting::Kind::number &&
            (entry.contains(QStringLiteral("min")) || entry.contains(QStringLiteral("max")))) {
            return wrong("only a number has min or max");
        }
        if (entry.contains(QStringLiteral("requires"))) {
            setting.needs = entry.value(QStringLiteral("requires")).toString();
            const auto toggle = std::ranges::find(settings, setting.needs, &PluginSetting::key);
            if (toggle == settings.end() || toggle->kind != PluginSetting::Kind::toggle) {
                return wrong("\"requires\" is the key of a toggle listed before it");
            }
        }
        if (entry.contains(QStringLiteral("link"))) {
            setting.link = entry.value(QStringLiteral("link")).toString();
            const QUrl url{setting.link};
            if (!url.isValid() || url.host().isEmpty() ||
                (url.scheme() != QStringLiteral("http") &&
                 url.scheme() != QStringLiteral("https"))) {
                return wrong("its link is an http or https address");
            }
        }
        settings.push_back(std::move(setting));
    }
    return std::nullopt;
}

// An icon named relative to the plugin's folder and within it, an
// SVG, as an absolute path; empty for anything else. Whether it is there is
// seen when it is drawn: a missing one leaves the label.
[[nodiscard]] QString iconIn(const QString& folder, const QJsonValue& value) {
    const auto name = value.toString();
    if (name.isEmpty() || QDir::isAbsolutePath(name) ||
        !name.endsWith(QStringLiteral(".svg"), Qt::CaseInsensitive)) {
        return {};
    }
    const auto path = QDir::cleanPath(QDir{folder}.filePath(name));
    if (!path.startsWith(QDir::cleanPath(folder) + QLatin1Char('/'))) {
        return {};
    }
    return path;
}

} // namespace

std::optional<Plugin> parsePluginManifest(const QByteArray& json, const QString& folder,
                                          QString* problem) {
    const auto fail = [problem](QString why) -> std::optional<Plugin> {
        if (problem != nullptr) {
            *problem = std::move(why);
        }
        return std::nullopt;
    };
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        return fail(
            QStringLiteral("plugin.json is not a JSON object: %1").arg(error.errorString()));
    }
    const auto object = document.object();
    static const QStringList known{QStringLiteral("schema"),      QStringLiteral("name"),
                                   QStringLiteral("description"), QStringLiteral("actions"),
                                   QStringLiteral("panels"),      QStringLiteral("providers"),
                                   QStringLiteral("triggers"),    QStringLiteral("settings"),
                                   QStringLiteral("status"),      QStringLiteral("icon")};
    for (const auto& key : object.keys()) {
        if (!known.contains(key)) {
            return fail(QStringLiteral("plugin.json has an unknown key \"%1\"").arg(key));
        }
    }
    if (object.value(QStringLiteral("schema")).toInt(-1) != manifest_schema) {
        return fail(QStringLiteral("plugin.json is not schema 1"));
    }
    Plugin plugin;
    plugin.name = QFileInfo{folder}.fileName();
    plugin.folder = folder;
    plugin.title = object.value(QStringLiteral("name")).toString().trimmed();
    plugin.description = object.value(QStringLiteral("description")).toString().trimmed();
    if (plugin.title.isEmpty()) {
        return fail(QStringLiteral("plugin.json has no name"));
    }
    if (object.contains(QStringLiteral("icon"))) {
        plugin.icon = iconIn(folder, object.value(QStringLiteral("icon")));
        if (plugin.icon.isEmpty()) {
            return fail(QStringLiteral(
                "\"icon\" is an SVG file in the plugin's folder, named relative to it"));
        }
    }
    const auto actions = object.value(QStringLiteral("actions"));
    const auto panels = object.value(QStringLiteral("panels"));
    const auto providers = object.value(QStringLiteral("providers"));
    const auto triggers = object.value(QStringLiteral("triggers"));
    if ((!actions.isUndefined() && !actions.isArray()) ||
        (!panels.isUndefined() && !panels.isArray()) ||
        (!providers.isUndefined() && !providers.isArray()) ||
        (!triggers.isUndefined() && !triggers.isArray())) {
        return fail(
            QStringLiteral("\"actions\", \"panels\", \"providers\" and \"triggers\" are lists"));
    }
    if (actions.toArray().isEmpty() && panels.toArray().isEmpty() &&
        providers.toArray().isEmpty() && triggers.toArray().isEmpty() &&
        object.value(QStringLiteral("status")).toArray().isEmpty()) {
        return fail(
            QStringLiteral("plugin.json has no actions, panels, providers, triggers or status"));
    }
    static const QStringList provider_keys{QStringLiteral("id"), QStringLiteral("provides"),
                                           QStringLiteral("run"), QStringLiteral("timeout")};
    for (const auto& value : providers.toArray()) {
        if (!value.isObject()) {
            return fail(QStringLiteral("a provider is not an object"));
        }
        const auto entry = value.toObject();
        for (const auto& key : entry.keys()) {
            if (!provider_keys.contains(key)) {
                return fail(QStringLiteral("a provider has an unknown key \"%1\"").arg(key));
            }
        }
        PluginProvider provider;
        provider.id = entry.value(QStringLiteral("id")).toString().trimmed();
        provider.provides = entry.value(QStringLiteral("provides")).toString();
        if (provider.id.isEmpty()) {
            return fail(QStringLiteral("a provider needs an id"));
        }
        if (provider.provides != QStringLiteral("lyrics") &&
            provider.provides != QStringLiteral("discography")) {
            return fail(QStringLiteral("provider \"%1\": \"provides\" is lyrics or discography")
                            .arg(provider.id));
        }
        for (const auto& word : entry.value(QStringLiteral("run")).toArray()) {
            if (!word.isString() || word.toString().isEmpty()) {
                return fail(
                    QStringLiteral("provider \"%1\": \"run\" is a list of words").arg(provider.id));
            }
            provider.run.push_back(word.toString());
        }
        if (provider.run.isEmpty()) {
            return fail(QStringLiteral("provider \"%1\" has nothing to run").arg(provider.id));
        }
        if (entry.contains(QStringLiteral("timeout"))) {
            const auto seconds = entry.value(QStringLiteral("timeout")).toInt(0);
            if (seconds < 1 || seconds > 120) {
                return fail(QStringLiteral("provider \"%1\": \"timeout\" is 1 to 120 seconds")
                                .arg(provider.id));
            }
            provider.timeout_seconds = seconds;
        }
        plugin.providers.push_back(std::move(provider));
    }
    static const QStringList panel_keys{QStringLiteral("id"),       QStringLiteral("label"),
                                        QStringLiteral("run"),      QStringLiteral("timeout"),
                                        QStringLiteral("library"),  QStringLiteral("refresh"),
                                        QStringLiteral("always"),   QStringLiteral("icon"),
                                        QStringLiteral("provided"), QStringLiteral("window")};
    for (const auto& value : panels.toArray()) {
        if (!value.isObject()) {
            return fail(QStringLiteral("a panel is not an object"));
        }
        const auto entry = value.toObject();
        for (const auto& key : entry.keys()) {
            if (!panel_keys.contains(key)) {
                return fail(QStringLiteral("a panel has an unknown key \"%1\"").arg(key));
            }
        }
        PluginPanel panel;
        panel.id = entry.value(QStringLiteral("id")).toString().trimmed();
        panel.label = entry.value(QStringLiteral("label")).toString().trimmed();
        if (panel.id.isEmpty() || panel.label.isEmpty()) {
            return fail(QStringLiteral("a panel needs an id and a label"));
        }
        if (std::ranges::any_of(plugin.panels,
                                [&panel](const auto& other) { return other.id == panel.id; })) {
            return fail(QStringLiteral("panel \"%1\" is there twice").arg(panel.id));
        }
        panel.icon = plugin.icon;
        if (entry.contains(QStringLiteral("icon"))) {
            panel.icon = iconIn(folder, entry.value(QStringLiteral("icon")));
            if (panel.icon.isEmpty()) {
                return fail(QStringLiteral("panel \"%1\": \"icon\" is an SVG file in the "
                                           "plugin's folder, named relative to it")
                                .arg(panel.id));
            }
        }
        for (const auto& word : entry.value(QStringLiteral("run")).toArray()) {
            if (!word.isString() || word.toString().isEmpty()) {
                return fail(
                    QStringLiteral("panel \"%1\": \"run\" is a list of words").arg(panel.id));
            }
            panel.run.push_back(word.toString());
        }
        if (panel.run.isEmpty()) {
            return fail(QStringLiteral("panel \"%1\" has nothing to run").arg(panel.id));
        }
        if (entry.contains(QStringLiteral("timeout"))) {
            const auto seconds = entry.value(QStringLiteral("timeout")).toInt(0);
            if (seconds < 1 || seconds > 300) {
                return fail(
                    QStringLiteral("panel \"%1\": \"timeout\" is 1 to 300 seconds").arg(panel.id));
            }
            panel.timeout_seconds = seconds;
        }
        if (entry.contains(QStringLiteral("library"))) {
            const auto asked = entry.value(QStringLiteral("library"));
            for (const auto& what : asked.toArray()) {
                if (what.toString() != QStringLiteral("artist-albums")) {
                    return fail(QStringLiteral("panel \"%1\": \"library\" is a list of what it "
                                               "is told: artist-albums")
                                    .arg(panel.id));
                }
                panel.artist_albums = true;
            }
            if (!asked.isArray()) {
                return fail(QStringLiteral("panel \"%1\": \"library\" is a list").arg(panel.id));
            }
        }
        if (entry.contains(QStringLiteral("provided"))) {
            // What a provider finds for it -- the artist's albums.
            const auto asked = entry.value(QStringLiteral("provided"));
            if (!asked.isArray()) {
                return fail(QStringLiteral("panel \"%1\": \"provided\" is a list").arg(panel.id));
            }
            for (const auto& what : asked.toArray()) {
                if (what.toString() != QStringLiteral("discography")) {
                    return fail(QStringLiteral("panel \"%1\": \"provided\" is a list of what it "
                                               "is told: discography")
                                    .arg(panel.id));
                }
                panel.discography = true;
            }
        }
        if (entry.contains(QStringLiteral("window"))) {
            if (!entry.value(QStringLiteral("window")).isBool()) {
                return fail(
                    QStringLiteral("panel \"%1\": \"window\" is true or false").arg(panel.id));
            }
            panel.window = entry.value(QStringLiteral("window")).toBool();
        }
        if (entry.contains(QStringLiteral("always"))) {
            if (!entry.value(QStringLiteral("always")).isBool()) {
                return fail(
                    QStringLiteral("panel \"%1\": \"always\" is true or false").arg(panel.id));
            }
            panel.always = entry.value(QStringLiteral("always")).toBool();
        }
        if (entry.contains(QStringLiteral("refresh"))) {
            const auto asked = entry.value(QStringLiteral("refresh"));
            if (!asked.isArray()) {
                return fail(QStringLiteral("panel \"%1\": \"refresh\" is a list").arg(panel.id));
            }
            for (const auto& when : asked.toArray()) {
                if (when.toString() != QStringLiteral("listening-room")) {
                    return fail(QStringLiteral("panel \"%1\": \"refresh\" is a list of when it is "
                                               "asked again: listening-room")
                                    .arg(panel.id));
                }
                panel.refresh_room = true;
            }
        }
        plugin.panels.push_back(std::move(panel));
    }
    static const QStringList action_keys{QStringLiteral("id"),     QStringLiteral("label"),
                                         QStringLiteral("for"),    QStringLiteral("run"),
                                         QStringLiteral("result"), QStringLiteral("timeout")};
    for (const auto& value : actions.toArray()) {
        if (!value.isObject()) {
            return fail(QStringLiteral("an action is not an object"));
        }
        const auto entry = value.toObject();
        for (const auto& key : entry.keys()) {
            if (!action_keys.contains(key)) {
                return fail(QStringLiteral("an action has an unknown key \"%1\"").arg(key));
            }
        }
        PluginAction action;
        action.id = entry.value(QStringLiteral("id")).toString().trimmed();
        action.label = entry.value(QStringLiteral("label")).toString().trimmed();
        if (action.id.isEmpty() || action.label.isEmpty()) {
            return fail(QStringLiteral("an action needs an id and a label"));
        }
        const auto scope = entry.value(QStringLiteral("for")).toString(QStringLiteral("albums"));
        if (scope == QStringLiteral("albums")) {
            action.scope = PluginAction::Scope::albums;
        } else if (scope == QStringLiteral("tracks")) {
            action.scope = PluginAction::Scope::tracks;
        } else {
            return fail(
                QStringLiteral("action \"%1\": \"for\" is albums or tracks").arg(action.id));
        }
        const auto run = entry.value(QStringLiteral("run")).toArray();
        for (const auto& word : run) {
            if (!word.isString() || word.toString().isEmpty()) {
                return fail(
                    QStringLiteral("action \"%1\": \"run\" is a list of words").arg(action.id));
            }
            action.run.push_back(word.toString());
        }
        if (action.run.isEmpty()) {
            return fail(QStringLiteral("action \"%1\" has nothing to run").arg(action.id));
        }
        const auto result =
            entry.value(QStringLiteral("result")).toString(QStringLiteral("notify"));
        if (result == QStringLiteral("none")) {
            action.result = PluginAction::Result::none;
        } else if (result == QStringLiteral("notify")) {
            action.result = PluginAction::Result::notify;
        } else if (result == QStringLiteral("copy")) {
            action.result = PluginAction::Result::copy;
        } else if (result == QStringLiteral("notify-and-copy")) {
            action.result = PluginAction::Result::notify_and_copy;
        } else if (result == QStringLiteral("list")) {
            action.result = PluginAction::Result::list;
        } else if (result == QStringLiteral("url")) {
            action.result = PluginAction::Result::url;
        } else {
            return fail(QStringLiteral("action \"%1\": \"result\" is none, notify, copy, "
                                       "notify-and-copy, list or url")
                            .arg(action.id));
        }
        if (entry.contains(QStringLiteral("timeout"))) {
            const auto seconds = entry.value(QStringLiteral("timeout")).toInt(0);
            if (seconds < 1 || seconds > 3600) {
                return fail(QStringLiteral("action \"%1\": \"timeout\" is 1 to 3600 seconds")
                                .arg(action.id));
            }
            action.timeout_seconds = seconds;
        }
        plugin.actions.push_back(std::move(action));
    }
    if (object.contains(QStringLiteral("settings"))) {
        const auto settings = object.value(QStringLiteral("settings"));
        if (!settings.isArray()) {
            return fail(QStringLiteral("\"settings\" is a list"));
        }
        if (auto why = readSettings(settings.toArray(), plugin.settings)) {
            return fail(*why);
        }
    }
    // After the settings: a trigger's interval can be one of them.
    if (auto why = readTriggers(triggers.toArray(), plugin)) {
        return fail(*why);
    }
    if (auto why = readStatuses(object.value(QStringLiteral("status")), plugin)) {
        return fail(*why);
    }
    return plugin;
}

QString pluginTriggerWhenName(const PluginTrigger::When when) {
    switch (when) {
    case PluginTrigger::When::albums_added:
        return QStringLiteral("albums-added");
    case PluginTrigger::When::library_changed:
        return QStringLiteral("library-changed");
    case PluginTrigger::When::every:
        return QStringLiteral("every");
    case PluginTrigger::When::start:
        return QStringLiteral("start");
    case PluginTrigger::When::hand:
        return QStringLiteral("hand");
    }
    return {};
}

namespace {

[[nodiscard]] int settingMinutes(const Plugin& plugin, const QString& key) {
    const auto setting = std::ranges::find(plugin.settings, key, &PluginSetting::key);
    if (setting == plugin.settings.end()) {
        return 0;
    }
    const auto value = pluginSettingValue(plugin.name, *setting);
    bool number = false;
    const auto minutes = setting->kind == PluginSetting::Kind::number
                             ? value.toInt(&number)
                             : value.toString().trimmed().toInt(&number);
    return number && minutes > 0 && minutes <= max_trigger_minutes ? minutes : 0;
}

} // namespace

int pluginTriggerMinutes(const Plugin& plugin, const PluginTrigger& trigger) {
    if (!std::ranges::contains(trigger.on, PluginTrigger::When::every)) {
        return 0;
    }
    return trigger.every_setting.isEmpty() ? trigger.every_minutes
                                           : settingMinutes(plugin, trigger.every_setting);
}

int pluginStatusMinutes(const Plugin& plugin, const PluginStatus& status) {
    return status.every_setting.isEmpty() ? status.every_minutes
                                          : settingMinutes(plugin, status.every_setting);
}

std::optional<PluginStatusContent> parsePluginStatus(const QByteArray& json, QString* problem) {
    const auto fail = [problem](QString why) -> std::optional<PluginStatusContent> {
        if (problem != nullptr) {
            *problem = std::move(why);
        }
        return std::nullopt;
    };
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        return fail(QStringLiteral("its answer is not a JSON object"));
    }
    const auto object = document.object();
    for (const auto& key : object.keys()) {
        if (key != QStringLiteral("text") && key != QStringLiteral("detail") &&
            key != QStringLiteral("count")) {
            return fail(QStringLiteral("its answer has an unknown key \"%1\"").arg(key));
        }
    }
    const auto words = object.value(QStringLiteral("text"));
    const auto detail = object.value(QStringLiteral("detail"));
    if ((!words.isUndefined() && !words.isString() && !words.isNull()) ||
        (!detail.isUndefined() && !detail.isString() && !detail.isNull())) {
        return fail(QStringLiteral("\"text\" and \"detail\" are text"));
    }
    PluginStatusContent content{
        .text = words.toString().simplified(), .detail = detail.toString().trimmed(), .count = 0};
    // A few words: the status bar is not a place for a sentence.
    constexpr qsizetype longest = 40;
    if (content.text.size() > longest) {
        return fail(QStringLiteral("\"text\" is %1 characters at most").arg(longest));
    }
    if (object.contains(QStringLiteral("count"))) {
        const auto count = object.value(QStringLiteral("count"));
        constexpr double most = 1'000'000;
        if (!count.isDouble() || count.toDouble() < 0 || count.toDouble() > most ||
            count.toDouble() != std::floor(count.toDouble())) {
            return fail(QStringLiteral("\"count\" is a whole number from 0"));
        }
        content.count = count.toInt();
    }
    return content;
}

std::optional<PluginList> parsePluginList(const QByteArray& json, QString* problem) {
    const auto fail = [problem](QString why) -> std::optional<PluginList> {
        if (problem != nullptr) {
            *problem = std::move(why);
        }
        return std::nullopt;
    };
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        return fail(QStringLiteral("its answer is not a JSON object: %1").arg(error.errorString()));
    }
    const auto object = document.object();
    for (const auto& key : object.keys()) {
        if (key != QStringLiteral("title") && key != QStringLiteral("items")) {
            return fail(QStringLiteral("its answer has an unknown key \"%1\"").arg(key));
        }
    }
    PluginList list;
    list.title = object.value(QStringLiteral("title")).toString().trimmed();
    const auto items = object.value(QStringLiteral("items"));
    if (!items.isArray()) {
        return fail(QStringLiteral("its answer has no items"));
    }
    for (const auto& value : items.toArray()) {
        const auto item = value.toObject();
        if (!value.isObject() || !item.value(QStringLiteral("text")).isString()) {
            return fail(QStringLiteral("an item has no text"));
        }
        for (const auto& key : item.keys()) {
            if (key != QStringLiteral("text") && key != QStringLiteral("detail") &&
                key != QStringLiteral("url")) {
                return fail(QStringLiteral("an item has an unknown key \"%1\"").arg(key));
            }
        }
        PluginList::Item read{.text = item.value(QStringLiteral("text")).toString(),
                              .detail = item.value(QStringLiteral("detail")).toString(),
                              .url = item.value(QStringLiteral("url")).toString()};
        // A link is a web page's: nothing else is opened from a plugin.
        if (!read.url.isEmpty() && !read.url.startsWith(QStringLiteral("https://")) &&
            !read.url.startsWith(QStringLiteral("http://"))) {
            return fail(QStringLiteral("a link is not http or https: %1").arg(read.url));
        }
        list.items.push_back(std::move(read));
    }
    return list;
}

namespace {

[[nodiscard]] bool httpUrl(const QString& url) {
    return url.startsWith(QStringLiteral("https://")) || url.startsWith(QStringLiteral("http://"));
}

// A link is a web page's -- or one of Melody's own, a vote at a
// listening party: nothing else is opened from a plugin.
[[nodiscard]] bool openableUrl(const QString& url) {
    return httpUrl(url) || url.startsWith(QStringLiteral("melody://"));
}

// An image or cover is a local file path, an http/https URL, or an engine-served
// melody://artist-image?… or melody://album-cover?… URL.
[[nodiscard]] bool imageSourceOk(const QString& source) {
    return QDir::isAbsolutePath(source) || httpUrl(source) ||
           source.startsWith(QStringLiteral("melody://artist-image?")) ||
           source.startsWith(QStringLiteral("melody://album-cover?"));
}

} // namespace

void leaveOutPanelsNotThere(
    PluginPanelContent& content,
    const std::function<bool(const QString& plugin, const QString& panel)>& there) {
    const auto missing_url = [&there](const QString& raw) {
        const QUrl url{raw};
        if (url.scheme() != QStringLiteral("melody") || url.host() != QStringLiteral("panel")) {
            return false;
        }
        const auto path = url.path().split(QLatin1Char('/'), Qt::SkipEmptyParts);
        return path.size() != 2 || !there(path.at(0), path.at(1));
    };
    const auto missing_button = [&missing_url](const PluginPanelContent::Button& button) {
        return missing_url(button.url);
    };
    std::erase_if(content.parts, [&missing_url](const PluginPanelContent::Part& part) {
        const auto* link = std::get_if<PluginPanelContent::Link>(&part);
        return link != nullptr && missing_url(link->url);
    });
    for (auto& part : content.parts) {
        std::visit(
            [&missing_button, &missing_url](auto& item) {
                if constexpr (requires { item.buttons; }) {
                    std::erase_if(item.buttons, missing_button);
                }
                if constexpr (requires { item.url; }) {
                    if (!item.url.isEmpty() && missing_url(item.url)) {
                        item.url.clear();
                    }
                }
            },
            part);
    }
}

std::optional<PluginPanelContent> parsePluginPanel(const QByteArray& json, QString* problem) {
    const auto fail = [problem](QString why) -> std::optional<PluginPanelContent> {
        if (problem != nullptr) {
            *problem = std::move(why);
        }
        return std::nullopt;
    };
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        return fail(QStringLiteral("its answer is not a JSON object: %1").arg(error.errorString()));
    }
    const auto object = document.object();
    for (const auto& key : object.keys()) {
        if (key != QStringLiteral("title") && key != QStringLiteral("parts") &&
            key != QStringLiteral("again_after")) {
            return fail(QStringLiteral("its answer has an unknown key \"%1\"").arg(key));
        }
    }
    const auto parts = object.value(QStringLiteral("parts"));
    if (!parts.isArray()) {
        return fail(QStringLiteral("its answer has no parts"));
    }
    PluginPanelContent content;
    content.title = object.value(QStringLiteral("title")).toString().trimmed();
    // Whole seconds, not so soon that it is asked without pause.
    if (const auto again = object.value(QStringLiteral("again_after")); !again.isUndefined()) {
        const auto seconds = again.toDouble(-1.0);
        if (!again.isDouble() || seconds != static_cast<int>(seconds) || seconds < 1.0 ||
            seconds > 60.0) {
            return fail(QStringLiteral("its again_after is not a whole number of seconds from 1 "
                                       "to 60"));
        }
        content.again_after = static_cast<int>(seconds);
    }
    using Role = PluginPanelContent::Role;
    // A button's role, normal when it names none.
    const auto role_of = [](const QJsonObject& button) -> std::optional<Role> {
        const auto role = button.value(QStringLiteral("role")).toString();
        if (role.isEmpty() || role == QStringLiteral("normal")) {
            return Role::normal;
        }
        if (role == QStringLiteral("primary")) {
            return Role::primary;
        }
        if (role == QStringLiteral("quiet")) {
            return Role::quiet;
        }
        return std::nullopt;
    };
    // An item's or a track's buttons; false when one is not a button.
    const auto read_buttons = [&role_of](const QJsonObject& part,
                                         std::vector<PluginPanelContent::Button>& into,
                                         const QString& key = QStringLiteral("buttons")) {
        for (const auto& listed : part.value(key).toArray()) {
            const auto button = listed.toObject();
            const auto role = role_of(button);
            PluginPanelContent::Button made{
                .text = button.value(QStringLiteral("text")).toString(),
                .action = button.value(QStringLiteral("action")).toString(),
                .value = button.value(QStringLiteral("value")).toString(),
                .on = button.value(QStringLiteral("on")).toBool(false),
                .role = role.value_or(Role::normal),
                .url = button.value(QStringLiteral("url")).toString(),
                .copy = button.value(QStringLiteral("copy")).toString()};
            // Exactly one of: an action to run, a page to open, or text to copy.
            const int targets = (made.action.isEmpty() ? 0 : 1) + (made.url.isEmpty() ? 0 : 1) +
                                (made.copy.isEmpty() ? 0 : 1);
            if (!listed.isObject() || !role || made.text.isEmpty() || targets != 1 ||
                (!made.url.isEmpty() && !openableUrl(made.url))) {
                return false;
            }
            into.push_back(std::move(made));
        }
        return true;
    };
    // An image or cover value: a single path/http(s) URL, or an array of up to
    // four fallback sources tried in order.
    const auto read_image_sources = [](const QJsonValue& raw, QString& primary,
                                       QStringList& fallbacks, QString& bad) -> bool {
        if (raw.isString()) {
            const auto source = raw.toString();
            if (!imageSourceOk(source)) {
                bad = source;
                return false;
            }
            primary = source;
            return true;
        }
        if (raw.isArray()) {
            const auto entries = raw.toArray();
            if (entries.isEmpty() || entries.size() > 4) {
                bad = QStringLiteral("(expected 1 to 4 sources)");
                return false;
            }
            for (const auto& item : entries) {
                if (!item.isString() || !imageSourceOk(item.toString())) {
                    bad = item.toString();
                    return false;
                }
                if (primary.isEmpty()) {
                    primary = item.toString();
                } else {
                    fallbacks.push_back(item.toString());
                }
            }
            return true;
        }
        return false;
    };
    for (const auto& value : parts.toArray()) {
        if (!value.isObject()) {
            return fail(QStringLiteral("a part is not an object"));
        }
        const auto part = value.toObject();
        // What a part is, by the one key that names it.
        std::optional<PluginPanelContent::Part> read;
        QStringList allowed;
        QString url;
        if (part.contains(QStringLiteral("heading"))) {
            read = PluginPanelContent::Heading{
                .text = part.value(QStringLiteral("heading")).toString()};
            allowed = {QStringLiteral("heading")};
        } else if (part.contains(QStringLiteral("paragraph"))) {
            read = PluginPanelContent::Paragraph{
                .text = part.value(QStringLiteral("paragraph")).toString()};
            allowed = {QStringLiteral("paragraph")};
        } else if (part.contains(QStringLiteral("image"))) {
            PluginPanelContent::Image image{.source = {},
                                            .fallbacks = {},
                                            .caption =
                                                part.value(QStringLiteral("caption")).toString(),
                                            .url = part.value(QStringLiteral("url")).toString()};
            allowed = {QStringLiteral("image"), QStringLiteral("caption"), QStringLiteral("url")};
            QString bad;
            if (!read_image_sources(part.value(QStringLiteral("image")), image.source,
                                    image.fallbacks, bad)) {
                return fail(QStringLiteral("an image is a file's absolute path or http(s) URL: %1")
                                .arg(bad));
            }
            url = image.url;
            read = std::move(image);
        } else if (part.contains(QStringLiteral("link"))) {
            // A link alone, drawn as a small button among its
            // neighbours; `detail` says what it is about.
            PluginPanelContent::Link link{.text = part.value(QStringLiteral("link")).toString(),
                                          .detail = part.value(QStringLiteral("detail")).toString(),
                                          .url = part.value(QStringLiteral("url")).toString()};
            allowed = {QStringLiteral("link"), QStringLiteral("detail"), QStringLiteral("url")};
            if (link.url.isEmpty()) {
                return fail(QStringLiteral("a link needs its url: %1").arg(link.text));
            }
            url = link.url;
            read = std::move(link);
        } else if (part.contains(QStringLiteral("input"))) {
            // A field to type in, its text told with every action.
            PluginPanelContent::Input input{
                .key = part.value(QStringLiteral("input")).toString(),
                .label = part.value(QStringLiteral("label")).toString(),
                .value = part.value(QStringLiteral("value")).toString(),
                .placeholder = part.value(QStringLiteral("placeholder")).toString(),
                .action = part.value(QStringLiteral("action")).toString(),
                .secret = part.value(QStringLiteral("secret")).toBool(false)};
            allowed = {QStringLiteral("input"),  QStringLiteral("label"),
                       QStringLiteral("value"),  QStringLiteral("placeholder"),
                       QStringLiteral("secret"), QStringLiteral("action")};
            if (input.key.isEmpty()) {
                return fail(QStringLiteral("an input needs its key"));
            }
            read = std::move(input);
        } else if (part.contains(QStringLiteral("toggle"))) {
            PluginPanelContent::Toggle toggle{
                .key = part.value(QStringLiteral("toggle")).toString(),
                .label = part.value(QStringLiteral("label")).toString(),
                .detail = part.value(QStringLiteral("detail")).toString(),
                .on = part.value(QStringLiteral("on")).toBool(false)};
            allowed = {QStringLiteral("toggle"), QStringLiteral("label"), QStringLiteral("detail"),
                       QStringLiteral("on")};
            if (toggle.key.isEmpty()) {
                return fail(QStringLiteral("a toggle needs its key"));
            }
            read = std::move(toggle);
        } else if (part.contains(QStringLiteral("button"))) {
            const auto role = role_of(part);
            if (!role) {
                return fail(QStringLiteral("a button's role is primary, normal or quiet"));
            }
            PluginPanelContent::ActionButton button{
                .text = part.value(QStringLiteral("button")).toString(),
                .action = part.value(QStringLiteral("action")).toString(),
                .value = part.value(QStringLiteral("value")).toString(),
                .role = *role,
                .url = part.value(QStringLiteral("url")).toString(),
                .copy = part.value(QStringLiteral("copy")).toString()};
            allowed = {QStringLiteral("button"), QStringLiteral("action"), QStringLiteral("value"),
                       QStringLiteral("role"),   QStringLiteral("url"),    QStringLiteral("copy")};
            const int targets = (button.action.isEmpty() ? 0 : 1) + (button.url.isEmpty() ? 0 : 1) +
                                (button.copy.isEmpty() ? 0 : 1);
            if (targets != 1) {
                return fail(QStringLiteral("a button needs one of action, url or copy: %1")
                                .arg(button.text));
            }
            url = button.url;
            read = std::move(button);
        } else if (part.contains(QStringLiteral("track"))) {
            // A track's row, its title over its artist, as Melody's.
            PluginPanelContent::Track track{
                .title = part.value(QStringLiteral("track")).toString(),
                .artist = part.value(QStringLiteral("artist")).toString(),
                .detail = part.value(QStringLiteral("detail")).toString(),
                .cover = {},
                .cover_fallbacks = {},
                .url = part.value(QStringLiteral("url")).toString(),
                .playing = part.value(QStringLiteral("playing")).toBool(false),
                .progress = std::nullopt,
                .buttons = {}};
            allowed = {QStringLiteral("track"),   QStringLiteral("artist"),
                       QStringLiteral("detail"),  QStringLiteral("cover"),
                       QStringLiteral("url"),     QStringLiteral("playing"),
                       QStringLiteral("buttons"), QStringLiteral("progress")};
            if (part.contains(QStringLiteral("progress"))) {
                // A whole number, 0 to 100.
                const auto progress = part.value(QStringLiteral("progress")).toDouble(-1.0);
                if (progress < 0.0 || progress > 100.0 || progress != std::floor(progress)) {
                    return fail(QStringLiteral("a track's progress is a whole number, 0 to 100"));
                }
                track.progress = static_cast<int>(progress);
            }
            if (const auto cover = part.value(QStringLiteral("cover"));
                !cover.isUndefined() && !cover.isNull() &&
                !(cover.isString() && cover.toString().isEmpty())) {
                QString bad;
                if (!read_image_sources(cover, track.cover, track.cover_fallbacks, bad)) {
                    return fail(
                        QStringLiteral("a cover is a file's absolute path or http(s) URL: %1")
                            .arg(bad));
                }
            }
            if (!read_buttons(part, track.buttons)) {
                return fail(
                    QStringLiteral("a row's button is {text, action or url, value?, on?, role?}"));
            }
            url = track.url;
            read = std::move(track);
        } else if (part.contains(QStringLiteral("status"))) {
            PluginPanelContent::Status status{
                .text = part.value(QStringLiteral("status")).toString(),
                .detail = part.value(QStringLiteral("detail")).toString(),
                .live = part.value(QStringLiteral("live")).toBool(false),
                .buttons = {}};
            allowed = {QStringLiteral("status"), QStringLiteral("detail"), QStringLiteral("live"),
                       QStringLiteral("buttons")};
            if (!read_buttons(part, status.buttons)) {
                return fail(QStringLiteral(
                    "a status's button is {text, action or url, value?, on?, role?}"));
            }
            read = std::move(status);
        } else if (part.contains(QStringLiteral("filters"))) {
            // Badges that say what the list beneath shows.
            PluginPanelContent::Filters filters;
            allowed = {QStringLiteral("filters")};
            if (!part.value(QStringLiteral("filters")).isArray() ||
                !read_buttons(part, filters.buttons, QStringLiteral("filters"))) {
                return fail(QStringLiteral("filters are a list of {text, action, value?, on?}"));
            }
            read = std::move(filters);
        } else if (part.contains(QStringLiteral("people"))) {
            PluginPanelContent::People people;
            allowed = {QStringLiteral("people")};
            const auto named = part.value(QStringLiteral("people"));
            if (!named.isArray()) {
                return fail(QStringLiteral("people are a list of names"));
            }
            for (const auto& each : named.toArray()) {
                if (!each.isString()) {
                    return fail(QStringLiteral("people are a list of names"));
                }
                if (const auto name = each.toString().trimmed(); !name.isEmpty()) {
                    people.names.push_back(name);
                }
            }
            read = std::move(people);
        } else if (part.contains(QStringLiteral("text"))) {
            PluginPanelContent::Item item{.text = part.value(QStringLiteral("text")).toString(),
                                          .detail = part.value(QStringLiteral("detail")).toString(),
                                          .url = part.value(QStringLiteral("url")).toString(),
                                          .buttons = {}};
            allowed = {QStringLiteral("text"), QStringLiteral("detail"), QStringLiteral("url"),
                       QStringLiteral("buttons")};
            if (!read_buttons(part, item.buttons)) {
                return fail(QStringLiteral(
                    "an item's button is {text, action or url, value?, on?, role?}"));
            }
            url = item.url;
            read = std::move(item);
        } else {
            return fail(QStringLiteral("a part is a heading, paragraph, text, track, status, "
                                       "people, filters, link, image, input, toggle or button"));
        }
        for (const auto& key : part.keys()) {
            if (!allowed.contains(key)) {
                return fail(QStringLiteral("a part has an unknown key \"%1\"").arg(key));
            }
        }
        if (!url.isEmpty() && !openableUrl(url)) {
            return fail(QStringLiteral("a link is not http, https or melody: %1").arg(url));
        }
        content.parts.push_back(std::move(*read));
    }
    return content;
}

QStringList pluginFolders() {
    // Named, these and no others: for writing a plugin elsewhere, and for
    // tests, on every platform.
    if (const auto named = qEnvironmentVariable("MELODY_PLUGIN_PATH"); !named.isEmpty()) {
        return named.split(QDir::listSeparator(), Qt::SkipEmptyParts);
    }
    QStringList folders;
    const auto add = [&folders](const QString& folder) {
        if (const auto clean = QDir::cleanPath(folder); !folders.contains(clean)) {
            folders.push_back(clean);
        }
    };
    for (const auto& data :
         QStandardPaths::standardLocations(QStandardPaths::GenericDataLocation)) {
        add(QDir{data}.filePath(QStringLiteral("melody/plugins")));
    }
    // The official ones, installed beside the program: on macOS the data
    // folders are not where it was installed.
    add(QDir{QCoreApplication::applicationDirPath()}.filePath(
        QStringLiteral("../share/melody/plugins")));
    return folders;
}

QString pluginStateDir(const QString& plugin_name) {
#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)
    const auto xdg = qEnvironmentVariable("XDG_STATE_HOME");
    const auto base = xdg.isEmpty() ? QDir::home().filePath(QStringLiteral(".local/state")) : xdg;
    return QDir{base}.filePath(QStringLiteral("melody/plugins/") + plugin_name);
#else
    return QDir{QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)}.filePath(
        QStringLiteral("melody/plugins/") + plugin_name);
#endif
}

QString pluginCacheDir(const QString& plugin_name) {
    return QDir{QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)}.filePath(
        QStringLiteral("melody/plugins/") + plugin_name);
}

std::vector<FoundPlugin> discoverPlugins() {
    std::vector<FoundPlugin> found;
    for (const auto& base : pluginFolders()) {
        const QDir directory{base};
        for (const auto& name :
             directory.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
            if (std::ranges::any_of(found,
                                    [&name](const auto& known) { return known.name == name; })) {
                continue;
            }
            FoundPlugin plugin{
                .name = name, .folder = directory.filePath(name), .plugin = {}, .problem = {}};
            QFile manifest{QDir{plugin.folder}.filePath(QStringLiteral("plugin.json"))};
            if (!manifest.open(QIODevice::ReadOnly)) {
                continue;
            }
            plugin.plugin = parsePluginManifest(manifest.readAll(), plugin.folder, &plugin.problem);
            found.push_back(std::move(plugin));
        }
    }
    return found;
}

QString pluginEnabledKey(const QString& name) { return QStringLiteral("plugins/enabled/") + name; }

bool pluginEnabled(const QString& name) {
    return QSettings{}.value(pluginEnabledKey(name), false).toBool();
}

std::vector<Plugin> enabledPlugins() {
    std::vector<Plugin> plugins;
    for (auto& found : discoverPlugins()) {
        if (found.plugin && pluginEnabled(found.name)) {
            plugins.push_back(std::move(*found.plugin));
        }
    }
    return plugins;
}

QString pluginSettingKey(const QString& plugin, const QString& key) {
    return QStringLiteral("plugins/settings/%1/%2").arg(plugin, key);
}

QString pluginSecretKey(const QString& plugin, const QString& key) {
    return QStringLiteral("plugins/secrets/%1/%2").arg(plugin, key);
}

bool isPluginSecretKey(const QString& settings_key) {
    return settings_key.startsWith(QStringLiteral("plugins/secrets/"));
}

QString pluginSecretsFile() {
    // Beside Melody's settings, wherever they are -- a test's own included.
    return QFileInfo{QSettings{}.fileName()}.dir().filePath(QStringLiteral("plugin-secrets.conf"));
}

namespace {

// The secrets file, made its owner's alone before anything is in it.
[[nodiscard]] std::unique_ptr<QSettings> openSecrets(const bool writing) {
    const auto path = pluginSecretsFile();
    if (writing) {
        QDir{}.mkpath(QFileInfo{path}.absolutePath());
        QFile file{path};
        if (!file.exists() && file.open(QIODevice::WriteOnly)) {
            file.close();
        }
        QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }
    return std::make_unique<QSettings>(path, QSettings::IniFormat);
}

} // namespace

void savePluginSecret(const QString& settings_key, const QString& value) {
    if (!isPluginSecretKey(settings_key)) {
        return;
    }
    auto secrets = openSecrets(true);
    const auto key = settings_key.mid(QStringLiteral("plugins/secrets/").size());
    if (value.isEmpty()) {
        secrets->remove(key);
    } else {
        secrets->setValue(key, value);
    }
    secrets->sync();
    QFile::setPermissions(pluginSecretsFile(), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

QVariant pluginSettingValue(const QString& plugin, const PluginSetting& setting) {
    if (setting.kind == PluginSetting::Kind::secret) {
        return openSecrets(false)->value(QStringLiteral("%1/%2").arg(plugin, setting.key),
                                         QString{});
    }
    const auto stored = QSettings{}.value(pluginSettingKey(plugin, setting.key));
    if (!stored.isValid()) {
        return setting.fallback;
    }
    if (setting.kind == PluginSetting::Kind::toggle) {
        return stored.toBool();
    }
    if (setting.kind == PluginSetting::Kind::number) {
        bool ok = false;
        int value = stored.toInt(&ok);
        if (!ok) {
            return setting.fallback;
        }
        if (setting.min && value < *setting.min) {
            value = *setting.min;
        }
        if (setting.max && value > *setting.max) {
            value = *setting.max;
        }
        return value;
    }
    // A choice no longer offered is the fallback's.
    if (setting.kind == PluginSetting::Kind::choice &&
        !setting.choices.contains(stored.toString())) {
        return setting.fallback;
    }
    return stored.toString();
}

namespace {

QJsonObject readPluginSettings(const Plugin& plugin, const QSettings& stored_all,
                               std::unique_ptr<QSettings>& secrets) {
    QJsonObject settings;
    for (const auto& setting : plugin.settings) {
        if (setting.kind == PluginSetting::Kind::secret) {
            if (!secrets) {
                secrets = openSecrets(false);
            }
            settings.insert(
                setting.key,
                secrets->value(QStringLiteral("%1/%2").arg(plugin.name, setting.key), QString{})
                    .toString());
            continue;
        }
        const auto stored = stored_all.value(pluginSettingKey(plugin.name, setting.key));
        if (setting.kind == PluginSetting::Kind::toggle) {
            settings.insert(setting.key,
                            stored.isValid() ? stored.toBool() : setting.fallback.toBool());
        } else if (setting.kind == PluginSetting::Kind::number) {
            bool ok = false;
            int value = stored.isValid() ? stored.toInt(&ok) : setting.fallback.toInt();
            if (stored.isValid() && !ok) {
                value = setting.fallback.toInt();
            }
            if (setting.min && value < *setting.min) {
                value = *setting.min;
            }
            if (setting.max && value > *setting.max) {
                value = *setting.max;
            }
            settings.insert(setting.key, value);
        } else if (setting.kind == PluginSetting::Kind::choice) {
            const auto chosen = stored.isValid() ? stored.toString() : setting.fallback.toString();
            settings.insert(setting.key, setting.choices.contains(chosen)
                                             ? chosen
                                             : setting.fallback.toString());
        } else {
            settings.insert(setting.key,
                            stored.isValid() ? stored.toString() : setting.fallback.toString());
        }
    }
    return settings;
}

} // namespace

QJsonObject pluginSettings(const Plugin& plugin) {
    std::unique_ptr<QSettings> secrets;
    return readPluginSettings(plugin, QSettings{}, secrets);
}

std::map<QString, QJsonObject> pluginSettings(const std::vector<Plugin>& plugins) {
    const QSettings stored;
    std::unique_ptr<QSettings> secrets;
    std::map<QString, QJsonObject> settings;
    for (const auto& plugin : plugins) {
        settings.emplace(plugin.name, readPluginSettings(plugin, stored, secrets));
    }
    return settings;
}

std::vector<PluginAlbum> pluginAlbums(std::vector<PluginTrack> tracks,
                                      const std::vector<std::string>& music_folders) {
    // In the order first met; an album without tags is its folder.
    std::vector<PluginAlbum> albums;
    std::map<std::string, std::size_t> index;
    for (auto& track : tracks) {
        const auto& artist = track.album_artist.empty() ? track.artist : track.album_artist;
        const auto key = track.album.empty() ? "\x01" + parentOf(track.path)
                                             : artist + '\x1f' + track.album + '\x1f' + track.date;
        auto [at, fresh] = index.emplace(key, albums.size());
        if (fresh) {
            albums.push_back(PluginAlbum{.artist = artist,
                                         .album = track.album,
                                         .date = track.date,
                                         .music_folder = {},
                                         .folder = {},
                                         .relative_folder = {},
                                         .tracks = {}});
        }
        albums[at->second].tracks.push_back(std::move(track));
    }
    for (auto& album : albums) {
        std::vector<std::string> folders;
        folders.reserve(album.tracks.size());
        for (const auto& track : album.tracks) {
            folders.push_back(parentOf(track.path));
        }
        album.folder = commonFolder(folders);
        album.music_folder = musicFolderOf(album.folder, music_folders);
        album.relative_folder = relativeTo(album.folder, album.music_folder);
    }
    return albums;
}

namespace {

// Albums as a run is given them, each with its tracks.
[[nodiscard]] QJsonArray albumsJson(const std::vector<PluginAlbum>& albums,
                                    const std::vector<std::string>& music_folders) {
    QJsonArray listed;
    for (const auto& album : albums) {
        QJsonArray tracks;
        for (const auto& track : album.tracks) {
            const auto root = musicFolderOf(track.path, music_folders);
            tracks.push_back(
                QJsonObject{{QStringLiteral("path"), text(track.path)},
                            {QStringLiteral("relative_path"), text(relativeTo(track.path, root))},
                            {QStringLiteral("title"), text(track.title)},
                            {QStringLiteral("artist"), text(track.artist)},
                            {QStringLiteral("track_number"), text(track.track_number)}});
        }
        listed.push_back(
            QJsonObject{{QStringLiteral("artist"), text(album.artist)},
                        {QStringLiteral("album"), text(album.album)},
                        {QStringLiteral("date"), text(album.date)},
                        {QStringLiteral("music_folder"), text(album.music_folder)},
                        {QStringLiteral("folder"), text(album.folder)},
                        {QStringLiteral("relative_folder"), text(album.relative_folder)},
                        {QStringLiteral("tracks"), tracks}});
    }
    return listed;
}

[[nodiscard]] QJsonObject engineOf(const PluginEngine& engine) {
    return QJsonObject{{QStringLiteral("name"), engine.name},
                       {QStringLiteral("address"), engine.address},
                       {QStringLiteral("here"), engine.here}};
}

} // namespace

QByteArray pluginInput(const PluginAction& action, const PluginEngine& engine,
                       const std::vector<PluginAlbum>& albums,
                       const std::vector<std::string>& music_folders, const QJsonObject& settings) {
    const QJsonObject input{{QStringLiteral("schema"), input_schema},
                            {QStringLiteral("action"), action.id},
                            {QStringLiteral("engine"), engineOf(engine)},
                            {QStringLiteral("albums"), albumsJson(albums, music_folders)},
                            {QStringLiteral("settings"), settings}};
    return QJsonDocument{input}.toJson(QJsonDocument::Compact);
}

QByteArray pluginTriggerInput(const PluginTrigger& trigger, const PluginTrigger::When when,
                              const PluginEngine& engine, const std::vector<PluginAlbum>& albums,
                              const std::vector<std::string>& music_folders,
                              const QJsonObject& settings) {
    QJsonArray folders;
    for (const auto& folder : music_folders) {
        folders.push_back(text(folder));
    }
    QJsonObject input{{QStringLiteral("schema"), input_schema},
                      {QStringLiteral("trigger"), trigger.id},
                      {QStringLiteral("on"), pluginTriggerWhenName(when)},
                      {QStringLiteral("engine"), engineOf(engine)},
                      {QStringLiteral("music_folders"), folders},
                      {QStringLiteral("settings"), settings}};
    if (when == PluginTrigger::When::albums_added) {
        input.insert(QStringLiteral("albums"), albumsJson(albums, music_folders));
    }
    return QJsonDocument{input}.toJson(QJsonDocument::Compact);
}

namespace {

[[nodiscard]] QJsonObject playingJson(const PluginTrack& playing,
                                      const std::optional<std::int64_t> duration_ms,
                                      const std::vector<std::string>& music_folders) {
    const auto root = musicFolderOf(playing.path, music_folders);
    return QJsonObject{
        {QStringLiteral("path"), text(playing.path)},
        {QStringLiteral("music_folder"), text(root)},
        {QStringLiteral("relative_path"), text(relativeTo(playing.path, root))},
        {QStringLiteral("title"), text(playing.title)},
        {QStringLiteral("artist"), text(playing.artist)},
        {QStringLiteral("album"), text(playing.album)},
        {QStringLiteral("album_artist"), text(playing.album_artist)},
        {QStringLiteral("date"), text(playing.date)},
        {QStringLiteral("track_number"), text(playing.track_number)},
        {QStringLiteral("duration_ms"),
         duration_ms ? QJsonValue{static_cast<double>(*duration_ms)} : QJsonValue{}}};
}

[[nodiscard]] QJsonObject engineJson(const PluginEngine& engine) {
    return QJsonObject{{QStringLiteral("name"), engine.name},
                       {QStringLiteral("address"), engine.address},
                       {QStringLiteral("here"), engine.here}};
}

} // namespace

namespace {

[[nodiscard]] QJsonObject tagsJson(const PluginTags& tags) {
    QJsonObject object;
    for (const auto& [name, values] : tags) {
        QJsonArray listed;
        for (const auto& value : values) {
            listed.push_back(text(value));
        }
        object.insert(text(name), listed);
    }
    return object;
}

[[nodiscard]] std::string firstOf(const PluginTags& tags, const char* name) {
    const auto found = tags.find(name);
    return found != tags.end() && !found->second.empty() ? found->second.front() : std::string{};
}

[[nodiscard]] QString quotedTerm(const std::string& value) {
    auto quoted = text(value);
    quoted.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + quoted + QLatin1Char('"');
}

[[nodiscard]] std::string folded(const std::string& value) {
    return text(value).simplified().toCaseFolded().toStdString();
}

} // namespace

QString pluginArtistQuery(const PluginTags& tags) {
    // The album artist where the track has one; a track without is its
    // artist's, and so are the albums of that artist's tracks without one.
    auto name = firstOf(tags, "albumartist");
    auto id = firstOf(tags, "musicbrainzalbumartistid");
    if (name.empty()) {
        name = firstOf(tags, "artist");
        id = firstOf(tags, "musicbrainzartistid");
    }
    if (name.empty()) {
        return {};
    }
    QStringList either{
        QStringLiteral("albumartist IS %1").arg(quotedTerm(name)),
        QStringLiteral("(albumartist MISSING AND artist IS %1)").arg(quotedTerm(name))};
    if (!id.empty()) {
        either << QStringLiteral("musicbrainzalbumartistid IS %1").arg(quotedTerm(id));
    }
    return either.join(QStringLiteral(" OR "));
}

QJsonArray pluginArtistAlbums(const std::vector<PluginLibraryTrack>& tracks,
                              const std::vector<std::string>& music_folders) {
    struct Album {
        std::string key;
        const PluginLibraryTrack* first{nullptr};
        PluginTags shared;
        std::size_t tracks{0};
    };
    std::vector<Album> albums;
    for (const auto& track : tracks) {
        const auto group = firstOf(track.tags, "musicbrainzreleasegroupid");
        auto artist = firstOf(track.tags, "albumartist");
        if (artist.empty()) {
            artist = firstOf(track.tags, "artist");
        }
        const auto key = !group.empty() ? "group\x1f" + group
                                        : "title\x1f" + folded(firstOf(track.tags, "album")) +
                                              "\x1f" + folded(artist);
        auto album = std::ranges::find(albums, key, &Album::key);
        if (album == albums.end()) {
            albums.push_back(Album{.key = key, .first = &track, .shared = track.tags, .tracks = 0});
            album = std::prev(albums.end());
        } else {
            // What every track of it says alike.
            std::erase_if(album->shared, [&track](const auto& field) {
                const auto found = track.tags.find(field.first);
                return found == track.tags.end() || found->second != field.second;
            });
        }
        ++album->tracks;
    }
    std::ranges::stable_sort(albums, {}, [](const Album& album) {
        return std::pair{firstOf(album.first->tags, "date"),
                         folded(firstOf(album.first->tags, "album"))};
    });
    QJsonArray answered;
    for (const auto& album : albums) {
        const auto& path = album.first->path;
        const auto slash = path.find_last_of('/');
        const auto folder = slash == std::string::npos ? std::string{} : path.substr(0, slash);
        const auto root = musicFolderOf(folder, music_folders);
        auto artist = firstOf(album.first->tags, "albumartist");
        if (artist.empty()) {
            artist = firstOf(album.first->tags, "artist");
        }
        answered.push_back(
            QJsonObject{{QStringLiteral("album"), text(firstOf(album.first->tags, "album"))},
                        {QStringLiteral("album_artist"), text(artist)},
                        {QStringLiteral("date"), text(firstOf(album.first->tags, "date"))},
                        {QStringLiteral("folder"), text(folder)},
                        {QStringLiteral("relative_folder"), text(relativeTo(folder, root))},
                        {QStringLiteral("tracks"), static_cast<double>(album.tracks)},
                        {QStringLiteral("tags"), tagsJson(album.shared)}});
    }
    return answered;
}

QByteArray pluginPanelInput(const PluginPanel& panel, const PluginEngine& engine,
                            const std::optional<PluginTrack>& playing,
                            const std::optional<std::int64_t> duration_ms,
                            const std::vector<std::string>& music_folders,
                            const QJsonObject& settings, const PluginPanelLibrary& library,
                            const std::optional<PluginPanelAction>& action) {
    QJsonValue told{QJsonValue::Null};
    if (playing) {
        auto object = playingJson(*playing, duration_ms, music_folders);
        object.insert(QStringLiteral("tags"), tagsJson(library.tags));
        told = object;
    }
    QJsonObject input{{QStringLiteral("schema"), input_schema},
                      {QStringLiteral("panel"), panel.id},
                      {QStringLiteral("engine"), engineJson(engine)},
                      {QStringLiteral("playing"), told},
                      {QStringLiteral("settings"), settings}};
    if (action) {
        auto told_action = action->more;
        told_action.insert(QStringLiteral("id"), action->id);
        told_action.insert(QStringLiteral("value"), action->value);
        input.insert(QStringLiteral("action"), told_action);
        input.insert(QStringLiteral("inputs"), action->inputs);
    }
    if (panel.discography && library.discography) {
        input.insert(QStringLiteral("discography"), *library.discography);
    }
    // Not asked, the library is not said to have none.
    if (panel.artist_albums && library.artist_tracks) {
        input.insert(QStringLiteral("artist_albums"),
                     pluginArtistAlbums(*library.artist_tracks, library.artist_folders));
    }
    return QJsonDocument{input}.toJson(QJsonDocument::Compact);
}

std::optional<PluginReleaseChoice> parsePluginReleaseChoice(const QUrl& link, QString* why) {
    const auto refuse = [why](const QString& said) {
        if (why != nullptr) {
            *why = said;
        }
        return std::nullopt;
    };
    if (link.scheme() != QStringLiteral("melody") || link.host() != QStringLiteral("choose") ||
        link.path() != QStringLiteral("/release")) {
        return refuse(QStringLiteral("not a melody://choose/release link"));
    }
    const QUrlQuery query{link};
    const auto value = [&query](const QString& key) {
        return query.queryItemValue(key, QUrl::FullyDecoded).trimmed();
    };
    const auto panel = value(QStringLiteral("panel")).split(QLatin1Char('/'));
    if (panel.size() != 2 || panel.at(0).isEmpty() || panel.at(1).isEmpty()) {
        return refuse(QStringLiteral("it names no panel to answer: panel=<plugin>/<panel>"));
    }
    PluginReleaseChoice choice{.plugin = panel.at(0),
                               .panel = panel.at(1),
                               .action = value(QStringLiteral("action")),
                               .artist = value(QStringLiteral("artist")),
                               .album = value(QStringLiteral("album")),
                               .release = value(QStringLiteral("release")),
                               .lengths_ms = {},
                               .titles = {}};
    if (choice.action.isEmpty()) {
        return refuse(QStringLiteral("it names no action to answer with"));
    }
    // A CD holds at most 99 tracks.
    const auto lengths = query.allQueryItemValues(QStringLiteral("length"));
    if (lengths.isEmpty() || lengths.size() > 99) {
        return refuse(QStringLiteral("it gives no tracks: length=<ms> for each"));
    }
    for (const auto& length : lengths) {
        bool number = false;
        const auto ms = length.toLongLong(&number);
        if (!number || ms <= 0) {
            return refuse(QStringLiteral("a track's length is not milliseconds: %1").arg(length));
        }
        choice.lengths_ms.push_back(ms);
    }
    choice.titles = query.allQueryItemValues(QStringLiteral("title"), QUrl::FullyDecoded);
    if (!choice.titles.isEmpty() && choice.titles.size() != lengths.size()) {
        return refuse(QStringLiteral("it gives %1 titles for %2 tracks")
                          .arg(choice.titles.size())
                          .arg(lengths.size()));
    }
    return choice;
}

std::optional<PluginLibraryLink> parsePluginLibraryLink(const QUrl& link, QString* why) {
    const auto refuse = [why](const QString& said) -> std::optional<PluginLibraryLink> {
        if (why != nullptr) {
            *why = said;
        }
        return std::nullopt;
    };
    if (link.scheme() != QStringLiteral("melody") || link.host() != QStringLiteral("library")) {
        return refuse(QStringLiteral("not a melody://library link"));
    }
    PluginLibraryLink parsed;
    const auto path = link.path();
    if (path == QStringLiteral("/show")) {
        parsed.action = PluginLibraryLink::Action::show;
    } else if (path == QStringLiteral("/play")) {
        parsed.action = PluginLibraryLink::Action::play;
    } else if (path == QStringLiteral("/queue")) {
        parsed.action = PluginLibraryLink::Action::queue;
    } else {
        return refuse(QStringLiteral("unknown library action: %1").arg(path));
    }
    const QUrlQuery query{link};
    const auto value = [&query](const QString& key) {
        return query.queryItemValue(key, QUrl::FullyDecoded).trimmed();
    };
    parsed.artist = value(QStringLiteral("artist"));
    parsed.album = value(QStringLiteral("album"));
    parsed.title = value(QStringLiteral("title"));
    parsed.artist_mbid = value(QStringLiteral("mbid"));
    parsed.fallback = value(QStringLiteral("fallback"));
    if (!parsed.fallback.isEmpty() && !httpUrl(parsed.fallback)) {
        return refuse(QStringLiteral("fallback is not an http or https URL"));
    }
    if (parsed.artist.isEmpty() && parsed.album.isEmpty() && parsed.title.isEmpty() &&
        parsed.artist_mbid.isEmpty()) {
        return refuse(QStringLiteral("it names no artist, album or track"));
    }
    return parsed;
}

QStringList pluginLibraryQueries(const PluginLibraryLink& link) {
    const auto term = [](const QString& text) { return quotedTerm(text.toStdString()); };
    QStringList artist_terms;
    if (!link.artist_mbid.isEmpty()) {
        const auto mbid = term(link.artist_mbid);
        artist_terms << QStringLiteral("musicbrainzalbumartistid IS %1").arg(mbid)
                     << QStringLiteral("musicbrainzartistid IS %1").arg(mbid);
    }
    if (!link.artist.isEmpty()) {
        const auto name = term(link.artist);
        artist_terms << QStringLiteral("albumartist IS %1").arg(name)
                     << QStringLiteral("artist IS %1").arg(name);
    }
    const QString artist_clause =
        artist_terms.isEmpty()
            ? QString{}
            : QStringLiteral("(%1)").arg(artist_terms.join(QStringLiteral(" OR ")));
    const auto combine = [&artist_clause](const QString& rest) {
        return artist_clause.isEmpty() ? rest
                                       : QStringLiteral("%1 AND %2").arg(artist_clause, rest);
    };

    QStringList candidates;
    if (!link.title.isEmpty()) {
        const auto title_is = QStringLiteral("title IS %1").arg(term(link.title));
        if (!link.album.isEmpty()) {
            candidates << combine(
                QStringLiteral("album IS %1 AND %2").arg(term(link.album), title_is));
        }
        candidates << combine(title_is);
        return candidates;
    }
    if (!link.album.isEmpty()) {
        candidates << combine(QStringLiteral("album IS %1").arg(term(link.album)));
        candidates << combine(QStringLiteral("album HAS %1").arg(term(link.album)));
        return candidates;
    }
    if (!artist_clause.isEmpty()) {
        candidates << artist_clause;
    }
    return candidates;
}

QByteArray pluginStatusInput(const PluginStatus& status, const PluginEngine& engine,
                             const QJsonObject& settings) {
    const QJsonObject input{{QStringLiteral("schema"), input_schema},
                            {QStringLiteral("status"), status.id},
                            {QStringLiteral("engine"), engineJson(engine)},
                            {QStringLiteral("settings"), settings}};
    return QJsonDocument{input}.toJson(QJsonDocument::Compact);
}

QByteArray pluginProviderInput(const PluginProvider& provider, const PluginEngine& engine,
                               const PluginTrack& playing,
                               const std::optional<std::int64_t> duration_ms,
                               const std::vector<std::string>& music_folders,
                               const QJsonObject& settings, const PluginTags& tags) {
    auto told = playingJson(playing, duration_ms, music_folders);
    told.insert(QStringLiteral("tags"), tagsJson(tags));
    const QJsonObject input{
        {QStringLiteral("schema"), input_schema},  {QStringLiteral("provide"), provider.provides},
        {QStringLiteral("provider"), provider.id}, {QStringLiteral("engine"), engineJson(engine)},
        {QStringLiteral("playing"), told},         {QStringLiteral("settings"), settings}};
    return QJsonDocument{input}.toJson(QJsonDocument::Compact);
}

std::optional<std::optional<PluginLyrics>> parsePluginLyrics(const QByteArray& json,
                                                             QString* problem) {
    const auto fail = [problem](QString why) -> std::optional<std::optional<PluginLyrics>> {
        if (problem != nullptr) {
            *problem = std::move(why);
        }
        return std::nullopt;
    };
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        return fail(QStringLiteral("its answer is not a JSON object: %1").arg(error.errorString()));
    }
    const auto object = document.object();
    for (const auto& key : object.keys()) {
        if (key != QStringLiteral("lyrics") && key != QStringLiteral("source")) {
            return fail(QStringLiteral("its answer has an unknown key \"%1\"").arg(key));
        }
    }
    if (!object.contains(QStringLiteral("lyrics"))) {
        return fail(QStringLiteral("its answer has no lyrics, not even null"));
    }
    const auto lyrics = object.value(QStringLiteral("lyrics"));
    if (lyrics.isNull() || (lyrics.isString() && lyrics.toString().trimmed().isEmpty())) {
        return std::optional<PluginLyrics>{};
    }
    if (!lyrics.isString()) {
        return fail(QStringLiteral("its lyrics are text, or null for none"));
    }
    return std::optional{PluginLyrics{.text = lyrics.toString(),
                                      .source = object.value(QStringLiteral("source")).toString()}};
}

std::optional<std::optional<QJsonObject>> parsePluginDiscography(const QByteArray& json,
                                                                 QString* problem) {
    const auto fail = [problem](QString why) -> std::optional<std::optional<QJsonObject>> {
        if (problem != nullptr) {
            *problem = std::move(why);
        }
        return std::nullopt;
    };
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        return fail(QStringLiteral("its answer is not a JSON object: %1").arg(error.errorString()));
    }
    const auto object = document.object();
    // An artist it does not know.
    if (object.isEmpty()) {
        return std::optional<QJsonObject>{};
    }
    for (const auto& key : object.keys()) {
        if (key != QStringLiteral("source") && key != QStringLiteral("albums")) {
            return fail(QStringLiteral("its answer has an unknown key \"%1\"").arg(key));
        }
    }
    if (!object.value(QStringLiteral("source")).isString() ||
        object.value(QStringLiteral("source")).toString().trimmed().isEmpty()) {
        return fail(QStringLiteral("its answer names no source"));
    }
    if (!object.value(QStringLiteral("albums")).isArray()) {
        return fail(QStringLiteral("its albums are a list"));
    }
    static const QStringList album_keys{QStringLiteral("title"), QStringLiteral("id"),
                                        QStringLiteral("date"),  QStringLiteral("kind"),
                                        QStringLiteral("url"),   QStringLiteral("master")};
    QJsonArray albums;
    for (const auto& value : object.value(QStringLiteral("albums")).toArray()) {
        const auto album = value.toObject();
        if (!value.isObject() || album.value(QStringLiteral("title")).toString().isEmpty()) {
            return fail(QStringLiteral("an album is an object with a title"));
        }
        for (const auto& key : album.keys()) {
            if (!album_keys.contains(key) || !album.value(key).isString()) {
                return fail(QStringLiteral("an album's \"%1\" is unknown, or not text").arg(key));
            }
        }
        // A page it links to is a web page's, as every link a plugin gives.
        if (const auto url = QUrl{album.value(QStringLiteral("url")).toString()};
            album.contains(QStringLiteral("url")) && url.scheme() != QStringLiteral("https") &&
            url.scheme() != QStringLiteral("http")) {
            return fail(QStringLiteral("an album's url is http or https"));
        }
        albums.append(album);
    }
    return std::optional{
        QJsonObject{{QStringLiteral("source"), object.value(QStringLiteral("source")).toString()},
                    {QStringLiteral("albums"), albums}}};
}

namespace {

void runPluginProgram(const Plugin& plugin, const QStringList& run, const int timeout_seconds,
                      QByteArray input, QObject* context, std::function<void(PluginOutcome)> done);

} // namespace

QString melodyCliProgram() {
    if (const auto explicit_cli = qEnvironmentVariable("MELODY_CLI").trimmed();
        !explicit_cli.isEmpty()) {
        return explicit_cli;
    }
    const QDir here{QCoreApplication::applicationDirPath()};
    // Installed beside Melody (or inside Melody.app/Contents/MacOS), or the
    // build tree's src/bench beside src/cli.
    for (const auto& candidate : {here.filePath(QStringLiteral("melody-cli")),
                                  here.filePath(QStringLiteral("../cli/melody-cli"))}) {
        if (QFileInfo{candidate}.isExecutable()) {
            return QDir::cleanPath(candidate);
        }
    }
    if (const auto found = QStandardPaths::findExecutable(QStringLiteral("melody-cli"));
        !found.isEmpty()) {
        return found;
    }
#ifdef Q_OS_MACOS
    // GUI apps started by launchd get /usr/bin:/bin:/usr/sbin:/sbin only.
    for (const auto& candidate : {QStringLiteral("/opt/homebrew/bin/melody-cli"),
                                  QStringLiteral("/usr/local/bin/melody-cli")}) {
        if (QFileInfo{candidate}.isExecutable()) {
            return candidate;
        }
    }
#endif
    return {};
}

QProcessEnvironment pluginProcessEnvironment(QProcessEnvironment env, const QString& state_dir,
                                             const QString& cache_dir, const QString& app_dir,
                                             const QString& melody_cli,
                                             const QString& engine_address,
                                             const QString& engine_password) {
    env.insert(QStringLiteral("MELODY_PLUGIN_STATE_DIR"), state_dir);
    env.insert(QStringLiteral("MELODY_PLUGIN_CACHE_DIR"), cache_dir);
    if (!melody_cli.isEmpty()) {
        env.insert(QStringLiteral("MELODY_CLI"), melody_cli);
    }
    if (!engine_address.isEmpty()) {
        env.insert(QStringLiteral("MELODY_SERVER"), engine_address);
    }
    if (!engine_password.isEmpty()) {
        env.insert(QStringLiteral("MELODY_PASSWORD"), engine_password);
    }
    // Append missing fallback directories to the end of PATH so GUI launches
    // with a stripped PATH (such as macOS .app bundles) still find melody-cli
    // and Homebrew tools, without ever shadowing entries in the user's PATH.
    auto entries =
        env.value(QStringLiteral("PATH")).split(QDir::listSeparator(), Qt::SkipEmptyParts);
    const auto has_dir = [&entries](const QString& candidate) {
        const auto clean = QDir::cleanPath(candidate);
        return std::ranges::any_of(entries, [&clean](const QString& existing) {
            return QDir::cleanPath(existing) == clean;
        });
    };
    const auto append_if_missing = [&entries, &has_dir](const QString& candidate) {
        if (candidate.isEmpty()) {
            return;
        }
        const auto clean = QDir::cleanPath(candidate);
        if (!clean.isEmpty() && !has_dir(clean)) {
            entries.push_back(clean);
        }
    };
    append_if_missing(app_dir);
    if (!melody_cli.isEmpty()) {
        const QFileInfo cli_info{melody_cli};
        if (cli_info.isAbsolute()) {
            append_if_missing(cli_info.absolutePath());
        }
    }
#ifdef Q_OS_MACOS
    for (const auto& fallback :
         {QStringLiteral("/opt/homebrew/bin"), QStringLiteral("/usr/local/bin")}) {
        if (QDir{fallback}.exists()) {
            append_if_missing(fallback);
        }
    }
#endif
    if (!entries.isEmpty()) {
        env.insert(QStringLiteral("PATH"), entries.join(QDir::listSeparator()));
    }
    return env;
}

void runPluginAction(const Plugin& plugin, const PluginAction& action, QByteArray input,
                     QObject* context, std::function<void(PluginOutcome)> done) {
    runPluginProgram(plugin, action.run, action.timeout_seconds, std::move(input), context,
                     std::move(done));
}

void runPluginPanel(const Plugin& plugin, const PluginPanel& panel, QByteArray input,
                    QObject* context, std::function<void(PluginOutcome)> done) {
    runPluginProgram(plugin, panel.run, panel.timeout_seconds, std::move(input), context,
                     std::move(done));
}

void runPluginTrigger(const Plugin& plugin, const PluginTrigger& trigger, QByteArray input,
                      QObject* context, std::function<void(PluginOutcome)> done) {
    runPluginProgram(plugin, trigger.run, trigger.timeout_seconds, std::move(input), context,
                     std::move(done));
}

void runPluginProvider(const Plugin& plugin, const PluginProvider& provider, QByteArray input,
                       QObject* context, std::function<void(PluginOutcome)> done) {
    runPluginProgram(plugin, provider.run, provider.timeout_seconds, std::move(input), context,
                     std::move(done));
}

void runPluginStatus(const Plugin& plugin, const PluginStatus& status, QByteArray input,
                     QObject* context, std::function<void(PluginOutcome)> done) {
    runPluginProgram(plugin, status.run, status.timeout_seconds, std::move(input), context,
                     std::move(done));
}

namespace {

void killProcessTree(QProcess* process) {
    if (process == nullptr || process->state() == QProcess::NotRunning) {
        return;
    }
#ifdef Q_OS_UNIX
    if (const qint64 pid = process->processId(); pid > 0) {
        ::kill(-static_cast<pid_t>(pid), SIGKILL);
    }
#endif
    process->kill();
}

// Parented to QCoreApplication rather than the caller's context so cancelling
// an in-flight run never calls waitForFinished() synchronously on the UI
// thread. At final application teardown, any straggler is reaped cleanly.
class PluginProcess final : public QProcess {
  public:
    using QProcess::QProcess;
    PluginProcess(const PluginProcess&) = delete;
    PluginProcess& operator=(const PluginProcess&) = delete;
    ~PluginProcess() override {
        disconnect();
        if (state() != QProcess::NotRunning) {
            killProcessTree(this);
            waitForFinished(200);
        }
    }
};

void runPluginProgram(const Plugin& plugin, const QStringList& run, const int timeout_seconds,
                      QByteArray input, QObject* context, std::function<void(PluginOutcome)> done) {
    auto* process = new PluginProcess(QCoreApplication::instance());
    process->setWorkingDirectory(plugin.folder);
    auto program = run.front();
    const auto melody_cli = melodyCliProgram();
    if (program.startsWith(QStringLiteral("./"))) {
        program = QDir{plugin.folder}.filePath(program.mid(2));
    } else if (program == QStringLiteral("melody-cli") && !melody_cli.isEmpty()) {
        program = melody_cli;
    }
    process->setProgram(program);
    process->setArguments(run.mid(1));
    const auto state_dir = pluginStateDir(plugin.name);
    const auto cache_dir = pluginCacheDir(plugin.name);
    QString engine_address;
    if (const auto doc = QJsonDocument::fromJson(input); doc.isObject()) {
        auto object = doc.object();
        engine_address = object.value(QStringLiteral("engine"))
                             .toObject()
                             .value(QStringLiteral("address"))
                             .toString()
                             .trimmed();
        object.insert(QStringLiteral("state_dir"), state_dir);
        object.insert(QStringLiteral("cache_dir"), cache_dir);
        input = QJsonDocument{object}.toJson(QJsonDocument::Compact);
    }
    const auto engine_password =
        QSettings{}.value(QLatin1String(SettingsKeys::engine_password_key)).toString().trimmed();
    const auto env = pluginProcessEnvironment(QProcessEnvironment::systemEnvironment(), state_dir,
                                              cache_dir, QCoreApplication::applicationDirPath(),
                                              melody_cli, engine_address, engine_password);
    process->setProcessEnvironment(env);
#ifdef Q_OS_UNIX
    process->setChildProcessModifier([] { ::setpgid(0, 0); });
#endif
    auto* timer = new QTimer(process);
    timer->setSingleShot(true);
    auto finished = std::make_shared<bool>(false);
    const QPointer<QObject> guard{context};
    const bool has_context = context != nullptr;
    auto finish = [process, timer, finished, guard, has_context,
                   done = std::move(done)](PluginOutcome outcome) {
        if (*finished) {
            return;
        }
        *finished = true;
        timer->stop();
        if (!has_context || !guard.isNull()) {
            done(std::move(outcome));
        }
        if (process->state() == QProcess::NotRunning) {
            process->deleteLater();
        }
    };
    if (context != nullptr) {
        QObject::connect(context, &QObject::destroyed, process, [process, timer, finished] {
            *finished = true;
            timer->stop();
            if (process->state() == QProcess::NotRunning) {
                process->deleteLater();
            } else {
                killProcessTree(process);
            }
        });
    }
    QObject::connect(
        timer, &QTimer::timeout, process, [process, finish, seconds = timeout_seconds] {
            killProcessTree(process);
            finish(PluginOutcome{.succeeded = false,
                                 .text = QStringLiteral("stopped after %1 seconds").arg(seconds)});
        });
    QObject::connect(
        process, &QProcess::errorOccurred, process,
        [process, finish](const QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) {
                finish(PluginOutcome{.succeeded = false,
                                     .text = QStringLiteral("could not start %1: %2")
                                                 .arg(process->program(), process->errorString())});
            }
        });
    QObject::connect(
        process, &QProcess::finished, process,
        [process, finish, finished](const int code, const QProcess::ExitStatus status) {
            if (*finished) {
                process->deleteLater();
                return;
            }
            const auto out = QString::fromUtf8(process->readAllStandardOutput()).trimmed();
            const auto err = QString::fromUtf8(process->readAllStandardError()).trimmed();
            if (status == QProcess::NormalExit && code == 0) {
                finish(PluginOutcome{.succeeded = true, .text = out});
            } else {
                finish(PluginOutcome{.succeeded = false,
                                     .text = !err.isEmpty() ? err
                                             : status == QProcess::CrashExit
                                                 ? QStringLiteral("it crashed")
                                                 : QStringLiteral("it ended with %1").arg(code)});
            }
        });
    process->start();
    process->write(input);
    process->closeWriteChannel();
    timer->start(timeout_seconds * 1000);
}

} // namespace

} // namespace trackknife::bench
