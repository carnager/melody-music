// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/color_scheme.hpp"
#include "workspace/settings_session.hpp"

#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace {

using namespace trackknife::bench;

bool writeFile(const QString& path, const QByteArray& content) {
    QFile file{path};
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           file.write(content) == content.size();
}

class EnvGuard final {
  public:
    EnvGuard(const char* name, const QString& value)
        : name_{name}, had_{qEnvironmentVariableIsSet(name)},
          previous_{qEnvironmentVariable(name)} {
        qputenv(name_, value.toUtf8());
    }
    ~EnvGuard() {
        if (had_) {
            qputenv(name_, previous_.toUtf8());
        } else {
            qunsetenv(name_);
        }
    }

  private:
    const char* name_;
    bool had_{false};
    QString previous_;
};

class ThemesTest final : public QObject {
    Q_OBJECT

  private slots:
    void shippedThemesLoadFromJson() {
        const auto dark = darkPalette();
        QCOMPARE(dark.color(QPalette::Window), QColor(0x2e, 0x2f, 0x32));
        QCOMPARE(dark.color(QPalette::Base), QColor(0x26, 0x27, 0x2a));
        QCOMPARE(dark.color(QPalette::Highlight), QColor(0x3a, 0x8e, 0xe6));
        QCOMPARE(dark.color(QPalette::Accent), QColor(0x3a, 0x8e, 0xe6));
        QCOMPARE(dark.color(QPalette::Disabled, QPalette::Text), QColor(0x86, 0x88, 0x8d));

        const auto light = lightPalette();
        QCOMPARE(light.color(QPalette::Window), QColor(0xef, 0xf0, 0xf2));
        QCOMPARE(light.color(QPalette::Base), QColor(0xff, 0xff, 0xff));
        QCOMPARE(light.color(QPalette::Highlight), QColor(0x2f, 0x7f, 0xd6));
        QCOMPARE(light.color(QPalette::Disabled, QPalette::Highlight), QColor(0xd5, 0xd8, 0xdc));
    }

    void minimalFourColorThemeDerivesRolesAndAppearance() {
        QString problem;
        const auto dark_theme = parseTheme(R"({
            "schema": 1,
            "name": "Nord",
            "colors": {
                "window": "#2e3440",
                "base": "#272c36",
                "text": "#eceff4",
                "accent": "#88c0d0"
            }
        })",
                                           QStringLiteral("nord"), &problem);
        QVERIFY2(dark_theme.has_value(), qPrintable(problem));
        QCOMPARE(dark_theme->name, QStringLiteral("Nord"));
        QCOMPARE(dark_theme->appearance, ThemeAppearance::dark);
        QCOMPARE(dark_theme->palette.color(QPalette::Window), QColor(0x2e, 0x34, 0x40));
        QCOMPARE(dark_theme->palette.color(QPalette::WindowText), QColor(0xec, 0xef, 0xf4));
        // Bright cyan accent gets dark text for contrast.
        QCOMPARE(dark_theme->palette.color(QPalette::HighlightedText), QColor(0x00, 0x00, 0x00));
        QCOMPARE(dark_theme->semantic.star, QColor(0xf5, 0xc5, 0x18));
        QVERIFY(!dark_theme->surfaces.hairline.has_value());

        const auto light_theme = parseTheme(R"({
            "schema": 1,
            "name": "Paper",
            "colors": {
                "window": "#f7f5f0",
                "base": "#ffffff",
                "text": "#222222",
                "accent": "#1e40af"
            }
        })",
                                            QStringLiteral("paper"), &problem);
        QVERIFY2(light_theme.has_value(), qPrintable(problem));
        QCOMPARE(light_theme->appearance, ThemeAppearance::light);
        QCOMPARE(light_theme->palette.color(QPalette::HighlightedText), QColor(0xff, 0xff, 0xff));
    }

    void extendsBuiltinAndAppliesOverrides() {
        QString problem;
        const auto amber = parseTheme(R"({
            "schema": 1,
            "name": "Dark Amber",
            "extends": "dark",
            "colors": {
                "accent": "#e68a3a",
                "star": "#ffd166",
                "selection": "#44e68a3a"
            }
        })",
                                      QStringLiteral("dark-amber"), &problem);
        QVERIFY2(amber.has_value(), qPrintable(problem));
        QCOMPARE(amber->appearance, ThemeAppearance::dark);
        QCOMPARE(amber->palette.color(QPalette::Window), QColor(0x2e, 0x2f, 0x32));
        QCOMPARE(amber->palette.color(QPalette::Highlight), QColor(0xe6, 0x8a, 0x3a));
        QCOMPARE(amber->semantic.star, QColor(0xff, 0xd1, 0x66));
        QVERIFY(amber->surfaces.selection.has_value());
        QCOMPARE(*amber->surfaces.selection, QColor(0xe6, 0x8a, 0x3a, 0x44));
    }

    void validationRejectsBadThemes() {
        QString problem;
        QVERIFY(!parseTheme(R"({"schema": 2, "name": "Bad", "colors": {}})",
                            QStringLiteral("bad-schema"), &problem));
        QVERIFY(problem.contains(QStringLiteral("schema")));

        QVERIFY(!parseTheme(R"({"schema": 1, "name": "Bad", "extra": true, "colors": {}})",
                            QStringLiteral("unknown-top"), &problem));
        QVERIFY(problem.contains(QStringLiteral("unknown key")));

        QVERIFY(!parseTheme(R"({
            "schema": 1,
            "name": "Bad",
            "extends": "dark",
            "colors": {"bogus": "#112233"}
        })",
                            QStringLiteral("unknown-color"), &problem));
        QVERIFY(problem.contains(QStringLiteral("unknown color")));

        QVERIFY(!parseTheme(R"({
            "schema": 1,
            "name": "Bad",
            "extends": "dark",
            "colors": {"accent": "red"}
        })",
                            QStringLiteral("bad-hex"), &problem));
        QVERIFY(problem.contains(QStringLiteral("#rrggbb")));

        QVERIFY(!parseTheme(R"({
            "schema": 1,
            "name": "Missing",
            "colors": {"window": "#111111"}
        })",
                            QStringLiteral("missing-core"), &problem));
        QVERIFY(problem.contains(QStringLiteral("missing required color")));

        QVERIFY(!parseTheme(R"({
            "schema": 1,
            "name": "Reserved",
            "extends": "dark",
            "colors": {}
        })",
                            QStringLiteral("system"), &problem));
        QVERIFY(problem.contains(QStringLiteral("reserved")));
    }

    void discoveryPrecedenceExtendsChainsCyclesAndApply() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QDir root{dir.path()};
        QVERIFY(root.mkdir(QStringLiteral("user")));
        QVERIFY(root.mkdir(QStringLiteral("shipped")));
        const QDir user{root.filePath(QStringLiteral("user"))};
        const QDir shipped{root.filePath(QStringLiteral("shipped"))};

        QVERIFY(writeFile(shipped.filePath(QStringLiteral("dark.json")), R"({
            "schema": 1,
            "name": "Dark",
            "appearance": "dark",
            "colors": {
                "window": "#2e2f32",
                "base": "#26272a",
                "text": "#e8e8ea",
                "accent": "#3a8ee6"
            }
        })"));
        // User overrides dark with a different accent.
        QVERIFY(writeFile(user.filePath(QStringLiteral("dark.json")), R"json({
            "schema": 1,
            "name": "Dark (Custom)",
            "appearance": "dark",
            "colors": {
                "window": "#202024",
                "base": "#18181c",
                "text": "#f0f0f2",
                "accent": "#d946ef"
            }
        })json"));
        // User theme extending user's dark override.
        QVERIFY(writeFile(user.filePath(QStringLiteral("violet.json")), R"({
            "schema": 1,
            "name": "Violet",
            "extends": "dark",
            "colors": {
                "star": "#f472b6",
                "hairline": "#33333b"
            }
        })"));
        // Circular inheritance between cycle-a and cycle-b.
        QVERIFY(writeFile(user.filePath(QStringLiteral("cycle-a.json")), R"({
            "schema": 1,
            "name": "Cycle A",
            "extends": "cycle-b",
            "colors": {}
        })"));
        QVERIFY(writeFile(user.filePath(QStringLiteral("cycle-b.json")), R"({
            "schema": 1,
            "name": "Cycle B",
            "extends": "cycle-a",
            "colors": {}
        })"));

        const EnvGuard guard{"MELODY_THEME_PATH",
                             user.absolutePath() + QDir::listSeparator() + shipped.absolutePath()};

        const auto found = discoverThemes();
        const auto find_by_id = [&found](const QString& id) -> const FoundTheme* {
            for (const auto& item : found) {
                if (item.id == id) {
                    return &item;
                }
            }
            return nullptr;
        };

        const auto* dark = find_by_id(QStringLiteral("dark"));
        QVERIFY(dark != nullptr && dark->theme.has_value());
        QCOMPARE(dark->theme->name, QStringLiteral("Dark (Custom)"));
        QCOMPARE(dark->theme->palette.color(QPalette::Highlight), QColor(0xd9, 0x46, 0xef));

        const auto* violet = find_by_id(QStringLiteral("violet"));
        QVERIFY(violet != nullptr && violet->theme.has_value());
        // Inherited user's overridden dark window colour.
        QCOMPARE(violet->theme->palette.color(QPalette::Window), QColor(0x20, 0x20, 0x24));
        QCOMPARE(violet->theme->semantic.star, QColor(0xf4, 0x72, 0xb6));
        QVERIFY(violet->theme->surfaces.hairline.has_value());
        QCOMPARE(*violet->theme->surfaces.hairline, QColor(0x33, 0x33, 0x3b));

        const auto* cycle_a = find_by_id(QStringLiteral("cycle-a"));
        QVERIFY(cycle_a != nullptr && !cycle_a->theme.has_value());
        QVERIFY(cycle_a->problem.contains(QStringLiteral("circular")));

        // Settings choices list "system" + only valid themes.
        const auto choices = SettingsSession::colorSchemes();
        QCOMPARE(choices.size(), std::size_t{3}); // system, dark, violet
        QCOMPARE(choices[0].value, QStringLiteral("system"));
        QCOMPARE(choices[1].value, QStringLiteral("dark"));
        QCOMPARE(choices[2].value, QStringLiteral("violet"));

        // Applying a valid custom theme updates palette, semantic and surfaces.
        ColorSchemes::instance().apply(QStringLiteral("violet"));
        QCOMPARE(ColorSchemes::instance().themeId(), QStringLiteral("violet"));
        QVERIFY(ColorSchemes::instance().ownPalette());
        QCOMPARE(QGuiApplication::palette().color(QPalette::Window), QColor(0x20, 0x20, 0x24));
        QCOMPARE(ColorSchemes::instance().semantic().star, QColor(0xf4, 0x72, 0xb6));
        QCOMPARE(ColorSchemes::instance().surfaces().hairline,
                 std::optional<QColor>{QColor(0x33, 0x33, 0x3b)});

        // Applying an unknown theme falls back cleanly to system.
        ColorSchemes::instance().apply(QStringLiteral("does-not-exist"));
        QCOMPARE(ColorSchemes::instance().themeId(), QStringLiteral("system"));
    }

    void headerSidebarPlayingTokensAndAccentOverride() {
        QString problem;
        const auto parsed = parseTheme(R"({
            "schema": 1,
            "name": "Three-Tone",
            "extends": "dark",
            "colors": {
                "header": "#181825",
                "sidebar": "#1e1e2e",
                "playing": "#a6e3a1",
                "selection": "#313244"
            }
        })",
                                       QStringLiteral("three-tone"), &problem);
        QVERIFY2(parsed.has_value(), qPrintable(problem));
        QCOMPARE(parsed->surfaces.header, std::optional<QColor>{QColor(0x18, 0x18, 0x25)});
        QCOMPARE(parsed->surfaces.sidebar, std::optional<QColor>{QColor(0x1e, 0x1e, 0x2e)});
        QCOMPARE(parsed->semantic.playing, std::optional<QColor>{QColor(0xa6, 0xe3, 0xa1)});
        QCOMPARE(parsed->surfaces.selection, std::optional<QColor>{QColor(0x31, 0x32, 0x44)});

        QTemporaryDir root;
        QVERIFY(root.isValid());
        QVERIFY(writeFile(root.filePath(QStringLiteral("three-tone.json")), R"({
            "schema": 1,
            "name": "Three-Tone",
            "extends": "dark",
            "colors": {
                "header": "#181825",
                "sidebar": "#1e1e2e",
                "playing": "#a6e3a1",
                "selection": "#313244"
            }
        })"));
        const EnvGuard guard{"MELODY_THEME_PATH", root.path()};

        // Explicit accent override replaces Highlight/Accent/HighlightedText/Link
        // and clears pinned selection while leaving explicit semantic `playing` intact.
        ColorSchemes::instance().apply(QStringLiteral("three-tone"), QColor(0xe6, 0x91, 0x38));
        QCOMPARE(QGuiApplication::palette().color(QPalette::Highlight), QColor(0xe6, 0x91, 0x38));
        QCOMPARE(QGuiApplication::palette().color(QPalette::Accent), QColor(0xe6, 0x91, 0x38));
        QCOMPARE(ColorSchemes::instance().accentOverride(), QColor(0xe6, 0x91, 0x38));
        QCOMPARE(ColorSchemes::instance().surfaces().header,
                 std::optional<QColor>{QColor(0x18, 0x18, 0x25)});
        QCOMPARE(ColorSchemes::instance().surfaces().sidebar,
                 std::optional<QColor>{QColor(0x1e, 0x1e, 0x2e)});
        QVERIFY(!ColorSchemes::instance().surfaces().selection.has_value());
        QCOMPARE(ColorSchemes::instance().semantic().playing,
                 std::optional<QColor>{QColor(0xa6, 0xe3, 0xa1)});

        // Resetting accent override restores the theme's own accent and pinned selection.
        ColorSchemes::instance().apply(QStringLiteral("three-tone"), QColor{});
        QCOMPARE(QGuiApplication::palette().color(QPalette::Highlight), QColor(0x3a, 0x8e, 0xe6));
        QVERIFY(!ColorSchemes::instance().accentOverride().isValid());
        QCOMPARE(ColorSchemes::instance().surfaces().selection,
                 std::optional<QColor>{QColor(0x31, 0x32, 0x44)});
        ColorSchemes::instance().apply(QLatin1String(system_theme_id), QColor{});
    }

    void hotReloadsEditedThemeFileAndKeepsPaletteOnSyntaxError() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto file_path = root.filePath(QStringLiteral("live.json"));
        QVERIFY(writeFile(file_path, R"({
            "schema": 1,
            "name": "Live",
            "appearance": "dark",
            "colors": {
                "window": "#202024",
                "base": "#18181c",
                "text": "#f0f0f2",
                "accent": "#3a8ee6"
            }
        })"));
        const EnvGuard guard{"MELODY_THEME_PATH", root.path()};

        ColorSchemes::instance().apply(QStringLiteral("live"), QColor{});
        QCOMPARE(QGuiApplication::palette().color(QPalette::Highlight), QColor(0x3a, 0x8e, 0xe6));

        // Broken JSON mid-edit must not reset the active palette.
        QSignalSpy applied_spy{&ColorSchemes::instance(), &ColorSchemes::applied};
        QVERIFY(writeFile(file_path, R"({ "schema": 1, broken )"));
        QTest::qWait(300);
        QCOMPARE(applied_spy.count(), 0);
        QCOMPARE(ColorSchemes::instance().themeId(), QStringLiteral("live"));
        QCOMPARE(QGuiApplication::palette().color(QPalette::Highlight), QColor(0x3a, 0x8e, 0xe6));

        // Saving a valid update (via atomic temp-and-rename as editors do)
        // reloads automatically and emits applied().
        const auto temp_path = root.filePath(QStringLiteral("live.json.tmp"));
        QVERIFY(writeFile(temp_path, R"({
            "schema": 1,
            "name": "Live",
            "appearance": "dark",
            "colors": {
                "window": "#202024",
                "base": "#18181c",
                "text": "#f0f0f2",
                "accent": "#e05a7a",
                "header": "#141418"
            }
        })"));
        QVERIFY(QFile::remove(file_path));
        QVERIFY(QFile::rename(temp_path, file_path));
        QTRY_COMPARE_WITH_TIMEOUT(applied_spy.count(), 1, 2000);
        QCOMPARE(QGuiApplication::palette().color(QPalette::Highlight), QColor(0xe0, 0x5a, 0x7a));
        QCOMPARE(ColorSchemes::instance().surfaces().header,
                 std::optional<QColor>{QColor(0x14, 0x14, 0x18)});

        ColorSchemes::instance().apply(QLatin1String(system_theme_id), QColor{});
    }
};

} // namespace

QTEST_MAIN(ThemesTest)
#include "themes_test.moc"
