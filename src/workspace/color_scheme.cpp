// SPDX-License-Identifier: GPL-3.0-only
#include "workspace/color_scheme.hpp"

#include "uicommon/colour_mix.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QGuiApplication>
#include <QIcon>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSettings>
#include <QStandardPaths>
#include <QStyleHints>
#include <QTimer>

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <set>
#include <string_view>

namespace trackknife::bench {
namespace {

constexpr int theme_schema = 1;
constexpr int max_extends_depth = 8;

struct Roles {
    QColor window, window_text, base, alternate_base, text, button, button_text, bright_text,
        highlight, highlighted_text, link, link_visited, placeholder, tooltip_base, tooltip_text,
        light, midlight, mid, dark, shadow, disabled_text, disabled_highlight,
        disabled_highlighted_text;
};

[[nodiscard]] float luma(const QColor& color) {
    return 0.2126F * color.redF() + 0.7152F * color.greenF() + 0.0722F * color.blueF();
}

[[nodiscard]] QPalette build(const Roles& roles) {
    QPalette palette;
    for (const auto group : {QPalette::Active, QPalette::Inactive, QPalette::Disabled}) {
        palette.setColor(group, QPalette::Window, roles.window);
        palette.setColor(group, QPalette::WindowText, roles.window_text);
        palette.setColor(group, QPalette::Base, roles.base);
        palette.setColor(group, QPalette::AlternateBase, roles.alternate_base);
        palette.setColor(group, QPalette::Text, roles.text);
        palette.setColor(group, QPalette::Button, roles.button);
        palette.setColor(group, QPalette::ButtonText, roles.button_text);
        palette.setColor(group, QPalette::BrightText, roles.bright_text);
        palette.setColor(group, QPalette::Highlight, roles.highlight);
        palette.setColor(group, QPalette::HighlightedText, roles.highlighted_text);
        palette.setColor(group, QPalette::Link, roles.link);
        palette.setColor(group, QPalette::LinkVisited, roles.link_visited);
        palette.setColor(group, QPalette::PlaceholderText, roles.placeholder);
        palette.setColor(group, QPalette::ToolTipBase, roles.tooltip_base);
        palette.setColor(group, QPalette::ToolTipText, roles.tooltip_text);
        palette.setColor(group, QPalette::Light, roles.light);
        palette.setColor(group, QPalette::Midlight, roles.midlight);
        palette.setColor(group, QPalette::Mid, roles.mid);
        palette.setColor(group, QPalette::Dark, roles.dark);
        palette.setColor(group, QPalette::Shadow, roles.shadow);
        palette.setColor(group, QPalette::Accent, roles.highlight);
    }
    for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText}) {
        palette.setColor(QPalette::Disabled, role, roles.disabled_text);
    }
    palette.setColor(QPalette::Disabled, QPalette::Highlight, roles.disabled_highlight);
    palette.setColor(QPalette::Disabled, QPalette::HighlightedText,
                     roles.disabled_highlighted_text);
    return palette;
}

[[nodiscard]] bool is_hex_digit(const QChar ch) {
    const auto u = ch.unicode();
    return (u >= '0' && u <= '9') || (u >= 'a' && u <= 'f') || (u >= 'A' && u <= 'F');
}

// Strict #rrggbb or #aarrggbb hex colours so typos are caught rather than
// silently parsed as named colours or invalid.
[[nodiscard]] std::optional<QColor> parse_hex_color(const QString& value) {
    if (!value.startsWith(QLatin1Char('#')) || (value.size() != 7 && value.size() != 9)) {
        return std::nullopt;
    }
    for (qsizetype i = 1; i < value.size(); ++i) {
        if (!is_hex_digit(value.at(i))) {
            return std::nullopt;
        }
    }
    const auto parsed = QColor::fromString(value);
    return parsed.isValid() ? std::optional<QColor>{parsed} : std::nullopt;
}

[[nodiscard]] bool known_top_key(const QString& key) {
    static const std::array keys{
        std::string_view{"schema"},  std::string_view{"name"},   std::string_view{"appearance"},
        std::string_view{"extends"}, std::string_view{"colors"},
    };
    const auto utf8 = key.toUtf8();
    return std::ranges::find(
               keys, std::string_view{utf8.constData(), static_cast<std::size_t>(utf8.size())}) !=
           keys.end();
}

[[nodiscard]] bool known_color_key(const QString& key) {
    static const std::array keys{
        // Core
        std::string_view{"window"},
        std::string_view{"base"},
        std::string_view{"text"},
        std::string_view{"accent"},
        // Palette overrides
        std::string_view{"window_text"},
        std::string_view{"alternate_base"},
        std::string_view{"button"},
        std::string_view{"button_text"},
        std::string_view{"bright_text"},
        std::string_view{"highlighted_text"},
        std::string_view{"link"},
        std::string_view{"link_visited"},
        std::string_view{"muted"},
        std::string_view{"tooltip_base"},
        std::string_view{"tooltip_text"},
        std::string_view{"light"},
        std::string_view{"midlight"},
        std::string_view{"mid"},
        std::string_view{"dark"},
        std::string_view{"shadow"},
        std::string_view{"disabled_text"},
        std::string_view{"disabled_accent"},
        std::string_view{"disabled_highlighted_text"},
        // Semantic
        std::string_view{"star"},
        std::string_view{"success"},
        std::string_view{"warning"},
        std::string_view{"error"},
        std::string_view{"playing"},
        // Surface overrides
        std::string_view{"header"},
        std::string_view{"sidebar"},
        std::string_view{"hairline"},
        std::string_view{"border"},
        std::string_view{"raised"},
        std::string_view{"hovered"},
        std::string_view{"pressed"},
        std::string_view{"sunken"},
        std::string_view{"row_hover"},
        std::string_view{"selection"},
        std::string_view{"dim"},
    };
    const auto utf8 = key.toUtf8();
    return std::ranges::find(
               keys, std::string_view{utf8.constData(), static_cast<std::size_t>(utf8.size())}) !=
           keys.end();
}

// A theme file parsed before `extends` inheritance is resolved.
struct RawTheme {
    QString id;
    QString name;
    QString path;
    std::optional<ThemeAppearance> appearance;
    std::optional<QString> extends_id;
    std::map<QString, QColor> colors;
    bool builtin{false};
};

[[nodiscard]] std::optional<RawTheme> parse_raw_theme(const QByteArray& bytes, const QString& id,
                                                      const bool builtin, QString* problem) {
    const auto fail = [problem](const QString& message) -> std::optional<RawTheme> {
        if (problem != nullptr) {
            *problem = message;
        }
        return std::nullopt;
    };
    if (id.isEmpty()) {
        return fail(QStringLiteral("theme id is empty"));
    }
    if (id.compare(QLatin1String(system_theme_id), Qt::CaseInsensitive) == 0) {
        return fail(QStringLiteral("\"system\" is reserved for following the desktop"));
    }
    QJsonParseError json_error;
    const auto document = QJsonDocument::fromJson(bytes, &json_error);
    if (json_error.error != QJsonParseError::NoError || !document.isObject()) {
        return fail(json_error.error != QJsonParseError::NoError
                        ? QStringLiteral("invalid JSON: %1").arg(json_error.errorString())
                        : QStringLiteral("theme file must be a JSON object"));
    }
    const auto root = document.object();
    for (auto it = root.constBegin(); it != root.constEnd(); ++it) {
        if (!known_top_key(it.key())) {
            return fail(QStringLiteral("unknown key \"%1\"").arg(it.key()));
        }
    }
    const auto schema_val = root.value(QStringLiteral("schema"));
    if (!schema_val.isDouble() || schema_val.toInt(-1) != theme_schema ||
        static_cast<double>(schema_val.toInt()) != schema_val.toDouble()) {
        return fail(QStringLiteral("schema must be %1").arg(theme_schema));
    }
    const auto name_val = root.value(QStringLiteral("name"));
    if (!name_val.isString() || name_val.toString().trimmed().isEmpty()) {
        return fail(QStringLiteral("name must be a non-empty string"));
    }
    RawTheme raw;
    raw.id = id;
    raw.name = name_val.toString().trimmed();
    raw.builtin = builtin;

    if (root.contains(QStringLiteral("appearance"))) {
        const auto app = root.value(QStringLiteral("appearance"));
        if (!app.isString()) {
            return fail(QStringLiteral("appearance must be \"light\" or \"dark\""));
        }
        if (app.toString() == QStringLiteral("light")) {
            raw.appearance = ThemeAppearance::light;
        } else if (app.toString() == QStringLiteral("dark")) {
            raw.appearance = ThemeAppearance::dark;
        } else {
            return fail(QStringLiteral("appearance must be \"light\" or \"dark\""));
        }
    }

    if (root.contains(QStringLiteral("extends"))) {
        const auto ext = root.value(QStringLiteral("extends"));
        if (!ext.isString() || ext.toString().trimmed().isEmpty()) {
            return fail(QStringLiteral("extends must be a non-empty theme id"));
        }
        raw.extends_id = ext.toString().trimmed();
    }

    const auto colors_val = root.value(QStringLiteral("colors"));
    if (!colors_val.isObject()) {
        return fail(QStringLiteral("colors must be a JSON object"));
    }
    const auto colors_obj = colors_val.toObject();
    for (auto it = colors_obj.constBegin(); it != colors_obj.constEnd(); ++it) {
        if (!known_color_key(it.key())) {
            return fail(QStringLiteral("unknown color \"%1\"").arg(it.key()));
        }
        if (!it.value().isString()) {
            return fail(QStringLiteral("color \"%1\" must be a hex string").arg(it.key()));
        }
        const auto parsed = parse_hex_color(it.value().toString());
        if (!parsed) {
            return fail(QStringLiteral("color \"%1\" must be #rrggbb or #aarrggbb").arg(it.key()));
        }
        raw.colors.emplace(it.key(), *parsed);
    }
    return raw;
}

[[nodiscard]] SemanticColors fallback_semantic(const bool is_dark) {
    return is_dark ? SemanticColors{.star = QColor{0xf5, 0xc5, 0x18},
                                    .success = QColor{0x5c, 0xc3, 0x6b},
                                    .warning = QColor{0xf0, 0xb0, 0x4a},
                                    .error = QColor{0xef, 0x6b, 0x6b},
                                    .playing = std::nullopt}
                   : SemanticColors{.star = QColor{0xf5, 0xc5, 0x18},
                                    .success = QColor{0x2e, 0x8b, 0x3a},
                                    .warning = QColor{0xb4, 0x6a, 0x00},
                                    .error = QColor{0xc0, 0x39, 0x2b},
                                    .playing = std::nullopt};
}

// Turn a merged colour map (after `extends` resolution) into a complete Theme,
// deriving any omitted non-core roles from window/base/text/accent.
[[nodiscard]] std::optional<Theme> finalize_theme(const QString& id, const QString& name,
                                                  const std::optional<ThemeAppearance> appearance,
                                                  const std::map<QString, QColor>& colors,
                                                  const bool builtin, QString* problem) {
    const auto fail = [problem](const QString& message) -> std::optional<Theme> {
        if (problem != nullptr) {
            *problem = message;
        }
        return std::nullopt;
    };
    const auto lookup = [&colors](const char* key) -> std::optional<QColor> {
        if (const auto it = colors.find(QLatin1String(key)); it != colors.end()) {
            return it->second;
        }
        return std::nullopt;
    };
    for (const auto* required : {"window", "base", "text", "accent"}) {
        if (!lookup(required)) {
            return fail(
                QStringLiteral("missing required color \"%1\"").arg(QLatin1String(required)));
        }
    }

    const auto window = *lookup("window");
    const auto base = *lookup("base");
    const auto text = *lookup("text");
    const auto accent = *lookup("accent");
    const auto resolved_appearance =
        appearance.value_or(luma(window) <= 0.5F ? ThemeAppearance::dark : ThemeAppearance::light);
    const bool is_dark = resolved_appearance == ThemeAppearance::dark;

    const auto pick = [&](const char* key, const QColor& fallback) {
        return lookup(key).value_or(fallback);
    };

    const auto button = pick("button", ui::mix(window, text, is_dark ? 0.06 : 0.05));
    const auto muted = pick("muted", ui::mix(text, base, 0.42));
    const auto highlighted_text =
        pick("highlighted_text",
             luma(accent) > 0.55F ? QColor{0x00, 0x00, 0x00} : QColor{0xff, 0xff, 0xff});
    const auto link = pick("link", is_dark ? accent.lighter(115) : accent.darker(110));

    const Roles roles{
        .window = window,
        .window_text = pick("window_text", text),
        .base = base,
        .alternate_base = pick("alternate_base", ui::mix(base, text, 0.03)),
        .text = text,
        .button = button,
        .button_text = pick("button_text", text),
        .bright_text = pick("bright_text", QColor{0xff, 0xff, 0xff}),
        .highlight = accent,
        .highlighted_text = highlighted_text,
        .link = link,
        .link_visited = pick("link_visited", ui::mix(link, QColor{0xa5, 0x8c, 0xf0}, 0.5)),
        .placeholder = muted,
        .tooltip_base = pick("tooltip_base", is_dark ? button : base),
        .tooltip_text = pick("tooltip_text", text),
        .light = pick("light", is_dark ? ui::mix(window, text, 0.16) : QColor{0xff, 0xff, 0xff}),
        .midlight = pick("midlight", ui::mix(window, text, is_dark ? 0.11 : 0.02)),
        .mid = pick("mid", is_dark ? ui::mix(window, QColor{0x00, 0x00, 0x00}, 0.08)
                                   : ui::mix(window, text, 0.16)),
        .dark = pick("dark", is_dark ? ui::mix(window, QColor{0x00, 0x00, 0x00}, 0.32)
                                     : ui::mix(window, text, 0.30)),
        .shadow = pick("shadow", is_dark ? QColor{0x00, 0x00, 0x00} : ui::mix(window, text, 0.55)),
        .disabled_text = pick("disabled_text", ui::mix(text, window, 0.52)),
        .disabled_highlight = pick("disabled_accent", ui::mix(window, text, 0.14)),
        .disabled_highlighted_text = pick("disabled_highlighted_text", muted),
    };

    const auto sem_defaults = fallback_semantic(is_dark);
    Theme theme;
    theme.id = id;
    theme.name = name;
    theme.appearance = resolved_appearance;
    theme.palette = build(roles);
    theme.semantic = SemanticColors{
        .star = pick("star", sem_defaults.star),
        .success = pick("success", sem_defaults.success),
        .warning = pick("warning", sem_defaults.warning),
        .error = pick("error", sem_defaults.error),
        .playing = lookup("playing"),
    };
    theme.surfaces = SurfaceColors{
        .header = lookup("header"),
        .sidebar = lookup("sidebar"),
        .hairline = lookup("hairline"),
        .border = lookup("border"),
        .raised = lookup("raised"),
        .hovered = lookup("hovered"),
        .pressed = lookup("pressed"),
        .sunken = lookup("sunken"),
        .row_hover = lookup("row_hover"),
        .selection = lookup("selection"),
        .dim = lookup("dim"),
    };
    theme.builtin = builtin;
    return theme;
}

[[nodiscard]] std::optional<RawTheme> load_builtin_raw(const QString& id) {
    QFile file{QStringLiteral(":/themes/%1.json").arg(id)};
    if (!file.open(QIODevice::ReadOnly)) {
        return std::nullopt;
    }
    return parse_raw_theme(file.readAll(), id, true, nullptr);
}

[[nodiscard]] std::optional<Theme> resolve_raw_theme(const QString& id,
                                                     const std::map<QString, RawTheme>& pool,
                                                     const std::map<QString, QString>& raw_errors,
                                                     QString* problem,
                                                     QStringList* source_paths = nullptr) {
    const auto fail = [problem](const QString& message) -> std::optional<Theme> {
        if (problem != nullptr) {
            *problem = message;
        }
        return std::nullopt;
    };

    std::vector<RawTheme> chain;
    std::set<QString> seen;
    QString current = id;
    for (int depth = 0; depth <= max_extends_depth; ++depth) {
        if (!seen.insert(current).second) {
            return fail(QStringLiteral("circular theme inheritance involving \"%1\"").arg(current));
        }
        if (const auto err = raw_errors.find(current); err != raw_errors.end()) {
            return fail(
                QStringLiteral("base theme \"%1\" is invalid: %2").arg(current, err->second));
        }
        const RawTheme* node = nullptr;
        std::optional<RawTheme> builtin_fallback;
        if (const auto it = pool.find(current); it != pool.end()) {
            node = &it->second;
        } else if (current == QStringLiteral("dark") || current == QStringLiteral("light")) {
            builtin_fallback = load_builtin_raw(current);
            if (builtin_fallback) {
                node = &*builtin_fallback;
            }
        }
        if (node == nullptr) {
            return fail(QStringLiteral("unknown base theme \"%1\"").arg(current));
        }
        chain.push_back(*node);
        if (source_paths != nullptr && !node->path.isEmpty() &&
            !node->path.startsWith(QLatin1Char(':')) && !source_paths->contains(node->path)) {
            source_paths->push_back(node->path);
        }
        if (!node->extends_id) {
            break;
        }
        if (depth == max_extends_depth) {
            return fail(
                QStringLiteral("theme inheritance exceeds %1 levels").arg(max_extends_depth));
        }
        current = *node->extends_id;
    }

    // Merge from oldest ancestor down to the leaf theme.
    std::map<QString, QColor> merged;
    std::optional<ThemeAppearance> appearance;
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        if (it->appearance) {
            appearance = it->appearance;
        }
        for (const auto& [key, color] : it->colors) {
            merged[key] = color;
        }
    }
    const auto& leaf = chain.front();
    return finalize_theme(leaf.id, leaf.name, appearance, merged, leaf.builtin, problem);
}

void apply_accent_to_palette(QPalette& palette, const QColor& accent, const bool is_dark) {
    if (!accent.isValid()) {
        return;
    }
    const QColor on_accent =
        luma(accent) > 0.55F ? QColor{0x00, 0x00, 0x00} : QColor{0xff, 0xff, 0xff};
    const QColor link = is_dark ? accent.lighter(115) : accent.darker(110);
    for (const auto group : {QPalette::Active, QPalette::Inactive}) {
        palette.setColor(group, QPalette::Highlight, accent);
        palette.setColor(group, QPalette::Accent, accent);
        palette.setColor(group, QPalette::HighlightedText, on_accent);
        palette.setColor(group, QPalette::Link, link);
    }
}

[[nodiscard]] bool same_theme(const Theme& a, const Theme& b) {
    return a.id == b.id && a.name == b.name && a.appearance == b.appearance &&
           a.palette == b.palette && a.semantic == b.semantic && a.surfaces == b.surfaces &&
           a.builtin == b.builtin;
}

[[nodiscard]] Theme builtin_theme(const QString& id) {
    const auto raw = load_builtin_raw(id);
    if (raw) {
        std::map<QString, RawTheme> pool;
        pool.emplace(id, *raw);
        if (auto resolved = resolve_raw_theme(id, pool, {}, nullptr)) {
            return *resolved;
        }
    }
    return {};
}

// The desktop's icon theme in the variant a scheme needs: its glyphs light
// on dark, dark on light. Papirus-Dark and Papirus-Light, breeze-dark and
// breeze, Adwaita... -- by the "-dark" and "-light" its family's names carry,
// among the themes installed. The theme itself when it has no such sibling.
[[nodiscard]] bool icon_theme_installed(const QString& name) {
    for (const auto& path : QIcon::themeSearchPaths()) {
        if (QFileInfo::exists(path + QLatin1Char('/') + name + QStringLiteral("/index.theme"))) {
            return true;
        }
    }
    return false;
}

} // namespace

QString iconThemeVariant(const QString& theme, const bool dark) {
    if (theme.isEmpty()) {
        return theme;
    }
    auto family = theme;
    for (const auto* suffix : {"-dark", "-light", "_dark", "_light"}) {
        if (family.endsWith(QLatin1String(suffix), Qt::CaseInsensitive)) {
            family.chop(static_cast<qsizetype>(std::strlen(suffix)));
            break;
        }
    }
    const auto capital = !family.isEmpty() && family.front().isUpper();
    const QStringList candidates =
        dark ? QStringList{family + (capital ? QStringLiteral("-Dark") : QStringLiteral("-dark")),
                           family + QStringLiteral("-dark"), family + QStringLiteral("-Dark")}
             : QStringList{family + (capital ? QStringLiteral("-Light") : QStringLiteral("-light")),
                           family + QStringLiteral("-light"), family + QStringLiteral("-Light"),
                           family};
    for (const auto& candidate : candidates) {
        if (candidate.compare(theme, Qt::CaseInsensitive) == 0 || icon_theme_installed(candidate)) {
            return candidate;
        }
    }
    return theme;
}

QString chosenThemeId() {
    const auto stored = QSettings{}
                            .value(QLatin1String(color_scheme_key), QLatin1String(system_theme_id))
                            .toString()
                            .trimmed();
    return stored.isEmpty() ? QLatin1String(system_theme_id) : stored;
}

QColor chosenAccentOverride() {
    const auto stored = QSettings{}.value(QLatin1String(accent_override_key)).toString().trimmed();
    const auto parsed = parse_hex_color(stored);
    return parsed.value_or(QColor{});
}

QStringList themeFolders() {
    if (const auto named = qEnvironmentVariable("MELODY_THEME_PATH"); !named.isEmpty()) {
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
        add(QDir{data}.filePath(QStringLiteral("melody/themes")));
    }
    add(QDir{QCoreApplication::applicationDirPath()}.filePath(
        QStringLiteral("../share/melody/themes")));
    return folders;
}

QString userThemesFolder() {
    return QDir{QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)}.filePath(
        QStringLiteral("melody/themes"));
}

std::optional<Theme> parseTheme(const QByteArray& bytes, const QString& id, QString* problem) {
    auto raw = parse_raw_theme(bytes, id, false, problem);
    if (!raw) {
        return std::nullopt;
    }
    std::map<QString, RawTheme> pool;
    pool.emplace(id, std::move(*raw));
    return resolve_raw_theme(id, pool, {}, problem);
}

std::vector<FoundTheme> discoverThemes() {
    std::vector<FoundTheme> found;
    std::map<QString, RawTheme> raw_pool;
    std::map<QString, QString> raw_errors;
    std::set<QString> seen_ids;

    const bool custom_path = !qEnvironmentVariable("MELODY_THEME_PATH").isEmpty();
    for (const auto& base : themeFolders()) {
        const QDir directory{base};
        for (const auto& entry : directory.entryInfoList(QStringList{QStringLiteral("*.json")},
                                                         QDir::Files, QDir::Name)) {
            const auto id = entry.completeBaseName();
            if (!seen_ids.insert(id).second) {
                continue;
            }
            FoundTheme item{
                .id = id,
                .path = entry.absoluteFilePath(),
                .source_paths = {},
                .theme = {},
                .problem = {},
                .builtin = false,
            };
            QFile file{item.path};
            if (!file.open(QIODevice::ReadOnly)) {
                item.problem = QStringLiteral("could not open file");
                raw_errors.emplace(id, item.problem);
                found.push_back(std::move(item));
                continue;
            }
            if (auto raw = parse_raw_theme(file.readAll(), id, false, &item.problem)) {
                raw->path = item.path;
                raw_pool.emplace(id, std::move(*raw));
            } else {
                raw_errors.emplace(id, item.problem);
            }
            found.push_back(std::move(item));
        }
    }

    if (!custom_path) {
        for (const auto* id_lit : {"light", "dark"}) {
            const auto id = QLatin1String(id_lit);
            if (!seen_ids.insert(id).second) {
                continue;
            }
            if (auto raw = load_builtin_raw(id)) {
                FoundTheme item{
                    .id = id,
                    .path = QStringLiteral(":/themes/%1.json").arg(id),
                    .source_paths = {},
                    .theme = {},
                    .problem = {},
                    .builtin = true,
                };
                raw->path = item.path;
                raw_pool.emplace(id, std::move(*raw));
                found.push_back(std::move(item));
            }
        }
    }

    for (auto& item : found) {
        if (!item.problem.isEmpty()) {
            continue;
        }
        item.theme =
            resolve_raw_theme(item.id, raw_pool, raw_errors, &item.problem, &item.source_paths);
    }

    // Shipped Light and Dark first, then user themes alphabetically by name.
    const auto rank = [](const FoundTheme& item) -> int {
        if (item.id == QStringLiteral("light")) {
            return 0;
        }
        if (item.id == QStringLiteral("dark")) {
            return 1;
        }
        return 2;
    };
    std::ranges::stable_sort(found, [&](const FoundTheme& a, const FoundTheme& b) {
        const auto ra = rank(a);
        const auto rb = rank(b);
        if (ra != rb) {
            return ra < rb;
        }
        const auto na = a.theme ? a.theme->name : a.id;
        const auto nb = b.theme ? b.theme->name : b.id;
        const auto cmp = na.compare(nb, Qt::CaseInsensitive);
        return cmp != 0 ? cmp < 0 : a.id < b.id;
    });
    return found;
}

QPalette darkPalette() { return builtin_theme(QStringLiteral("dark")).palette; }

QPalette lightPalette() { return builtin_theme(QStringLiteral("light")).palette; }

SemanticColors defaultSemanticColors(const bool dark) {
    const auto theme = builtin_theme(dark ? QStringLiteral("dark") : QStringLiteral("light"));
    return theme.semantic.star.isValid() ? theme.semantic : fallback_semantic(dark);
}

ColorSchemes& ColorSchemes::instance() {
    static ColorSchemes schemes;
    return schemes;
}

ColorSchemes::ColorSchemes() : semantic_{defaultSemanticColors(false)} {}

void ColorSchemes::applyTheme(const Theme& theme, const QColor& accent_override) {
    auto palette = theme.palette;
    auto surfaces = theme.surfaces;
    const bool is_dark = theme.appearance == ThemeAppearance::dark;
    if (accent_override.isValid()) {
        apply_accent_to_palette(palette, accent_override, is_dark);
        // Let selection follow the user's chosen accent rather than staying on
        // the base theme's pinned selection tint.
        surfaces.selection.reset();
    }
    QGuiApplication::setPalette(palette);
    own_ = true;
    semantic_ = theme.semantic;
    surfaces_ = surfaces;
    active_theme_ = theme;
}

void ColorSchemes::watchThemeFiles(const QStringList& paths) {
    watched_files_ = paths;
    if (paths.isEmpty()) {
        if (watcher_ != nullptr) {
            if (!watcher_->files().isEmpty()) {
                watcher_->removePaths(watcher_->files());
            }
            if (!watcher_->directories().isEmpty()) {
                watcher_->removePaths(watcher_->directories());
            }
        }
        if (reload_timer_ != nullptr) {
            reload_timer_->stop();
        }
        return;
    }
    if (watcher_ == nullptr) {
        watcher_ = new QFileSystemWatcher(this);
        reload_timer_ = new QTimer(this);
        reload_timer_->setSingleShot(true);
        reload_timer_->setInterval(150);
        connect(watcher_, &QFileSystemWatcher::fileChanged, this, &ColorSchemes::scheduleReload);
        connect(watcher_, &QFileSystemWatcher::directoryChanged, this,
                &ColorSchemes::scheduleReload);
        connect(reload_timer_, &QTimer::timeout, this, &ColorSchemes::reloadWatchedTheme);
    }
    if (!watcher_->files().isEmpty()) {
        watcher_->removePaths(watcher_->files());
    }
    if (!watcher_->directories().isEmpty()) {
        watcher_->removePaths(watcher_->directories());
    }
    QStringList dirs;
    for (const auto& path : paths) {
        if (QFileInfo::exists(path)) {
            watcher_->addPath(path);
        }
        const auto dir = QFileInfo{path}.absolutePath();
        if (!dir.isEmpty() && !dirs.contains(dir) && QDir{dir}.exists()) {
            dirs.push_back(dir);
        }
    }
    if (!dirs.isEmpty()) {
        watcher_->addPaths(dirs);
    }
}

void ColorSchemes::scheduleReload() {
    if (reload_timer_ != nullptr) {
        reload_timer_->start();
    }
}

void ColorSchemes::reloadWatchedTheme() {
    if (theme_id_ == QLatin1String(system_theme_id) || watched_files_.isEmpty()) {
        return;
    }
    const auto themes = discoverThemes();
    const auto it = std::ranges::find_if(
        themes, [this](const FoundTheme& item) { return item.id == theme_id_; });
    if (it == themes.end() || !it->theme) {
        // Keep the current palette while the user is mid-edit with invalid JSON,
        // and re-arm the watcher so the next valid save reloads automatically.
        watchThemeFiles(watched_files_);
        return;
    }
    watchThemeFiles(it->source_paths);
    if (active_theme_ && same_theme(*active_theme_, *it->theme)) {
        return;
    }
    applyTheme(*it->theme, accent_override_);
    const bool dark_icons = it->theme->appearance == ThemeAppearance::dark;
    if (desktop_icon_theme_) {
        const auto icon_theme = iconThemeVariant(*desktop_icon_theme_, dark_icons);
        if (icon_theme != QIcon::themeName()) {
            QIcon::setThemeName(icon_theme);
            ++icon_revision_;
        }
    }
    emit applied();
}

void ColorSchemes::apply(const QString& requested_id) {
    apply(requested_id, chosenAccentOverride());
}

void ColorSchemes::apply(const QString& requested_id, const QColor& accent_override) {
    if (!desktop_icon_theme_) {
        desktop_icon_theme_ = QIcon::themeName();
    }
    accent_override_ = accent_override.isValid() ? accent_override : QColor{};
    const auto id =
        requested_id.trimmed().isEmpty() ? QLatin1String(system_theme_id) : requested_id.trimmed();
    bool applied_custom = false;
    bool dark_icons = false;
    QStringList watch_paths;

    if (id != QLatin1String(system_theme_id)) {
        const auto themes = discoverThemes();
        if (const auto it = std::ranges::find_if(
                themes, [&id](const FoundTheme& item) { return item.id == id && item.theme; });
            it != themes.end()) {
            theme_id_ = id;
            applyTheme(*it->theme, accent_override_);
            dark_icons = it->theme->appearance == ThemeAppearance::dark;
            watch_paths = it->source_paths;
            applied_custom = true;
        } else if (id == QStringLiteral("dark") || id == QStringLiteral("light")) {
            const auto builtin = builtin_theme(id);
            theme_id_ = id;
            applyTheme(builtin, accent_override_);
            dark_icons = builtin.appearance == ThemeAppearance::dark;
            applied_custom = true;
        }
    }

    if (!applied_custom) {
        theme_id_ = QLatin1String(system_theme_id);
        active_theme_.reset();
        // The desktop's own, unset, to follow it; the dark theme only where
        // the desktop says dark and hands over a light palette.
        QGuiApplication::setPalette(QPalette{});
        own_ = false;
        surfaces_ = {};
        const auto* hints = QGuiApplication::styleHints();
        if (hints != nullptr && hints->colorScheme() == Qt::ColorScheme::Dark &&
            luma(QGuiApplication::palette().color(QPalette::Window)) > 0.5F) {
            const auto dark = builtin_theme(QStringLiteral("dark"));
            applyTheme(dark, accent_override_);
            dark_icons = true;
        } else {
            const bool desktop_dark =
                QGuiApplication::palette().color(QPalette::Window).lightness() < 128;
            semantic_ = defaultSemanticColors(desktop_dark);
            dark_icons = desktop_dark;
            if (accent_override_.isValid()) {
                auto desktop = QGuiApplication::palette();
                apply_accent_to_palette(desktop, accent_override_, desktop_dark);
                QGuiApplication::setPalette(desktop);
            }
        }
    }

    watchThemeFiles(watch_paths);

    // Icons to match: the desktop's own theme with its colours, else its
    // variant for the theme in use.
    const auto icon_theme =
        !own_ ? *desktop_icon_theme_ : iconThemeVariant(*desktop_icon_theme_, dark_icons);
    if (icon_theme != QIcon::themeName()) {
        QIcon::setThemeName(icon_theme);
        ++icon_revision_;
    }
    if (!following_) {
        following_ = true;
        if (const auto* hints = QGuiApplication::styleHints(); hints != nullptr) {
            connect(hints, &QStyleHints::colorSchemeChanged, this, [this] {
                if (theme_id_ == QLatin1String(system_theme_id)) {
                    apply(QLatin1String(system_theme_id), accent_override_);
                }
            });
        }
    }
    emit applied();
}

std::optional<QColor> styleColour(const lists::StyleColour colour) {
    const auto palette = QGuiApplication::palette();
    const auto& semantic = ColorSchemes::instance().semantic();
    switch (colour) {
    case lists::StyleColour::none:
        break;
    case lists::StyleColour::quiet:
        return palette.color(QPalette::PlaceholderText);
    case lists::StyleColour::accent:
        return palette.color(QPalette::Highlight).lighter(115);
    case lists::StyleColour::link:
        return palette.color(QPalette::Link);
    case lists::StyleColour::link_visited:
        return palette.color(QPalette::LinkVisited);
    case lists::StyleColour::success:
        return semantic.success;
    case lists::StyleColour::warning:
        return semantic.warning;
    case lists::StyleColour::error:
        return semantic.error;
    }
    return std::nullopt;
}

} // namespace trackknife::bench
