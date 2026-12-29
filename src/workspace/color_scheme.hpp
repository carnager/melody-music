// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "trackknife/lists/list_view.hpp"

#include <QColor>
#include <QObject>
#include <QPalette>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <optional>
#include <vector>

class QFileSystemWatcher;
class QTimer;

namespace trackknife::bench {

// Settings › General › Appearance, as stored: "system", "light", "dark", or
// any user theme's id (its filename without .json).
inline constexpr auto color_scheme_key = "appearance/color-scheme";
inline constexpr auto accent_override_key = "appearance/accent-override";
inline constexpr auto system_theme_id = "system";

enum class ThemeAppearance : std::uint8_t { light, dark };

// Semantic colours that do not have a QPalette role of their own.
struct SemanticColors {
    QColor star;
    QColor success;
    QColor warning;
    QColor error;
    // Currently playing track / tab indicator; unset falls back to accent.
    std::optional<QColor> playing;

    friend bool operator==(const SemanticColors&, const SemanticColors&) = default;
};

// Optional overrides for the chrome surfaces TrackknifeStyle otherwise mixes
// from QPalette. Unset fields fall back to the style's palette mixes.
struct SurfaceColors {
    std::optional<QColor> header;
    std::optional<QColor> sidebar;
    std::optional<QColor> hairline;
    std::optional<QColor> border;
    std::optional<QColor> raised;
    std::optional<QColor> hovered;
    std::optional<QColor> pressed;
    std::optional<QColor> sunken;
    std::optional<QColor> row_hover;
    std::optional<QColor> selection;
    std::optional<QColor> dim;

    friend bool operator==(const SurfaceColors&, const SurfaceColors&) = default;
};

// One loaded theme, ready to apply.
struct Theme {
    QString id;
    QString name;
    ThemeAppearance appearance{ThemeAppearance::dark};
    QPalette palette;
    SemanticColors semantic;
    SurfaceColors surfaces;
    bool builtin{false};
};

// One theme file found during discovery, either usable or explaining why not.
struct FoundTheme {
    QString id;
    QString path;
    // On-disk files in this theme's inheritance chain (self + ancestors), for
    // live reloading when edited.
    QStringList source_paths;
    std::optional<Theme> theme;
    QString problem;
    bool builtin{false};
};

// What theme id is chosen in Settings now ("system", "light", "dark", or a
// user theme id).
[[nodiscard]] QString chosenThemeId();

// What accent override is chosen in Settings now; invalid QColor when using
// the active theme's own accent.
[[nodiscard]] QColor chosenAccentOverride();

// Folders searched for *.json theme files, in precedence order (first wins).
// MELODY_THEME_PATH replaces all of them when set.
[[nodiscard]] QStringList themeFolders();

// The user's writable themes folder (~/.local/share/melody/themes on Linux,
// ~/Library/Application Support/melody/themes on macOS).
[[nodiscard]] QString userThemesFolder();

// Discover every theme file across themeFolders() plus the shipped Light and
// Dark themes (unless MELODY_THEME_PATH is set). Invalid files are kept with
// `problem` filled in so Settings can report them.
[[nodiscard]] std::vector<FoundTheme> discoverThemes();

// Parse a single standalone theme JSON document (with `extends` resolved
// against the shipped Light/Dark themes when named).
[[nodiscard]] std::optional<Theme> parseTheme(const QByteArray& bytes, const QString& id,
                                              QString* problem = nullptr);

// The two shipped palettes, loaded from themes/light.json and themes/dark.json.
[[nodiscard]] QPalette lightPalette();
[[nodiscard]] QPalette darkPalette();

// Default semantic colours for a dark or light ground (used when following the
// desktop's own palette under "system").
[[nodiscard]] SemanticColors defaultSemanticColors(bool dark);

// The icon theme `theme` in the variant whose glyphs suit a dark or a light
// ground -- Papirus-Dark and Papirus-Light, breeze-dark and breeze -- among
// the themes installed; `theme` itself when it has no such sibling.
[[nodiscard]] QString iconThemeVariant(const QString& theme, bool dark);

// Applies the chosen theme to the application: its palette, semantic colours,
// optional surface overrides, and matching icon theme variant. For "system",
// follows the desktop's own palette -- unless the desktop says it is dark and
// hands over a light palette, when the shipped dark theme stands in.
class ColorSchemes final : public QObject {
    Q_OBJECT

  public:
    [[nodiscard]] static ColorSchemes& instance();

    void apply(const QString& theme_id);
    void apply(const QString& theme_id, const QColor& accent_override);
    // Whatever Settings holds now.
    void applyChosen() { apply(chosenThemeId(), chosenAccentOverride()); }
    [[nodiscard]] const QString& themeId() const { return theme_id_; }
    [[nodiscard]] const QColor& accentOverride() const { return accent_override_; }
    // Whether a Melody theme palette is in use (explicitly chosen, or the dark
    // theme standing in for a desktop that gave none).
    [[nodiscard]] bool ownPalette() const { return own_; }
    // Changes when the icon theme does: a cache of drawn icons keyed by it
    // knows to draw them again.
    [[nodiscard]] int iconRevision() const { return icon_revision_; }
    [[nodiscard]] const SemanticColors& semantic() const { return semantic_; }
    [[nodiscard]] const SurfaceColors& surfaces() const { return surfaces_; }

  signals:
    void applied();

  private:
    ColorSchemes();
    void applyTheme(const Theme& theme, const QColor& accent_override);
    void watchThemeFiles(const QStringList& paths);
    void scheduleReload();
    void reloadWatchedTheme();

    QString theme_id_{QLatin1String(system_theme_id)};
    QColor accent_override_;
    bool own_{false};
    bool following_{false};
    // The desktop's icon theme, as it was before any theme was applied.
    std::optional<QString> desktop_icon_theme_;
    int icon_revision_{0};
    SemanticColors semantic_;
    SurfaceColors surfaces_;
    std::optional<Theme> active_theme_;
    QStringList watched_files_;
    QFileSystemWatcher* watcher_{nullptr};
    QTimer* reload_timer_{nullptr};
};

// A style word's colour in the theme shown; none for no colour.
[[nodiscard]] std::optional<QColor> styleColour(lists::StyleColour colour);

} // namespace trackknife::bench
