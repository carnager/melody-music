// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariant>

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace trackknife::bench {

// A plugin is a program apart, in a folder of its own with a
// plugin.json, that Melody runs and talks to in JSON. Level 1: actions in
// the context menus of track lists and the library.
struct PluginAction {
    enum class Scope : std::uint8_t { albums, tracks };
    // What the output is for; `list` is JSON for a window of rows; `url`
    // opens each http, https or melody link printed on stdout.
    enum class Result : std::uint8_t { none, notify, copy, notify_and_copy, list, url };

    QString id;
    QString label;
    // One run per album chosen, or one with every track.
    Scope scope{Scope::albums};
    // The program and its arguments, without a shell; a first word starting
    // with "./" is in the plugin's folder.
    QStringList run;
    Result result{Result::notify};
    int timeout_seconds{120};
};

// A side panel the plugin fills for what is playing -- run when
// the track changes and the panel is open, its answer drawn by Melody.
struct PluginPanel {
    QString id;
    QString label;
    // An SVG in the plugin's folder, as an absolute path -- its
    // tab shows it in place of the label; else the plugin's icon, if any.
    QString icon;
    QStringList run;
    int timeout_seconds{30};
    // `"library": ["artist-albums"]` -- told the playing
    // artist's albums in the library.
    bool artist_albums{false};
    // `"refresh": ["listening-room"]` -- asked again whenever the
    // listening room changes, not only with the track.
    bool refresh_room{false};
    // `"always": true` -- asked with nothing playing too, `playing`
    // then null: a panel of controls, not about the track.
    bool always{false};
    // `"provided": ["discography"]` -- told the playing artist's
    // albums an enabled provider lists, where one does.
    bool discography{false};
    // `"window": true` -- in a window of its own, opened when it
    // is wanted, not among the side panels.
    bool window{false};
};

// Something a plugin finds for Melody when Melody has none --
// lyrics, first: asked about what plays when the engine finds no lyrics in
// its files, a run for each question.
struct PluginProvider {
    QString id;
    // What it finds: "lyrics".
    QString provides;
    QStringList run;
    int timeout_seconds{30};
};

// A program a plugin runs on its own -- when albums come into the
// library, when the library changes, every so often, when Melody starts, or
// when asked from the Workspace menu -- nothing chosen and nothing playing.
struct PluginTrigger {
    enum class When : std::uint8_t { albums_added, library_changed, every, start, hand };

    QString id;
    // Its entry under Workspace › Run, when it runs by hand.
    QString label;
    std::vector<When> on;
    // When it runs every so often: so many minutes, or the setting holding
    // them -- none, or not a number, and it does not.
    int every_minutes{0};
    QString every_setting;
    QStringList run;
    // What it prints, said as a notification; else only a failure is said.
    bool notify{false};
    // And put on the clipboard -- an invite, to paste to a friend.
    bool copy{false};
    int timeout_seconds{600};
};
// How a trigger's `on` is written: "albums-added", "library-changed", ….
[[nodiscard]] QString pluginTriggerWhenName(PluginTrigger::When when);

// A few words a plugin keeps in the status bar -- new releases,
// downloads under way -- asked when the plugins are made, every so often,
// and after its panel answered a press. Pressed, it shows that panel.
struct PluginStatus {
    QString id;
    QStringList run;
    // Asked every so many minutes, or as the setting of that key says --
    // none, and only when the plugins are made and after its panel answers.
    int every_minutes{0};
    QString every_setting;
    // One of its plugin's panels: shown and asked when it is pressed; empty,
    // pressing asks it again.
    QString panel;
    int timeout_seconds{30};
};

// What a plugin asks to be set, shown under it in Settings › Plugins and
// handed to it with every run: an address, an account's token.
struct PluginSetting {
    enum class Kind : std::uint8_t { text, secret, toggle, choice, number, multiline, folder };

    QString key;
    QString label;
    QString help;
    Kind kind{Kind::text};
    // Its value until one is set: text, a choice, an int, or on/off; a secret has none.
    QVariant fallback;
    QStringList choices;
    std::optional<int> min;
    std::optional<int> max;
    // The key of a toggle listed before it -- an optional feature
    // -- without which it is greyed out; empty, it always applies.
    QString needs;
    // A page about it, http or https, shown beside it.
    QString link;
};

struct Plugin {
    // The folder's name: what it is enabled by.
    QString name;
    QString title;
    QString description;
    QString folder;
    // An SVG in its folder, as an absolute path, or empty.
    QString icon;
    std::vector<PluginAction> actions;
    std::vector<PluginPanel> panels;
    std::vector<PluginProvider> providers;
    std::vector<PluginTrigger> triggers;
    std::vector<PluginStatus> statuses;
    std::vector<PluginSetting> settings;
};

// How many minutes apart a trigger runs, its setting read; 0, it does not.
[[nodiscard]] int pluginTriggerMinutes(const Plugin& plugin, const PluginTrigger& trigger);
// The same for a status: 0, it is not asked on a clock.
[[nodiscard]] int pluginStatusMinutes(const Plugin& plugin, const PluginStatus& status);

// A manifest read, or why it cannot be: every key checked, none guessed.
[[nodiscard]] std::optional<Plugin> parsePluginManifest(const QByteArray& json,
                                                        const QString& folder, QString* problem);

// The folders plugins are looked for in: melody/plugins under the user's
// data folder first, then the system's ($XDG_DATA_DIRS), then the one
// installed beside the program. $MELODY_PLUGIN_PATH, set, names them instead.
[[nodiscard]] QStringList pluginFolders();

// Host-managed per-plugin state and cache folders, passed to every plugin run
// as `state_dir` / `cache_dir` in the input JSON and via MELODY_PLUGIN_*_DIR.
[[nodiscard]] QString pluginStateDir(const QString& plugin_name);
[[nodiscard]] QString pluginCacheDir(const QString& plugin_name);

struct FoundPlugin {
    // The folder's name, and the plugin when its manifest reads.
    QString name;
    QString folder;
    std::optional<Plugin> plugin;
    QString problem;
};
// Every plugin found, by name, the user's before the system's of a name.
[[nodiscard]] std::vector<FoundPlugin> discoverPlugins();

// Settings key a plugin is enabled under; off until it is.
[[nodiscard]] QString pluginEnabledKey(const QString& name);
[[nodiscard]] bool pluginEnabled(const QString& name);
// The plugins found, read and enabled.
[[nodiscard]] std::vector<Plugin> enabledPlugins();

// A setting's place among Melody's settings. A secret's is a draft's only:
// saved, it goes to pluginSecretsFile(), readable by its owner alone, never
// with the other settings.
[[nodiscard]] QString pluginSettingKey(const QString& plugin, const QString& key);
[[nodiscard]] QString pluginSecretKey(const QString& plugin, const QString& key);
[[nodiscard]] bool isPluginSecretKey(const QString& settings_key);
[[nodiscard]] QString pluginSecretsFile();
void savePluginSecret(const QString& settings_key, const QString& value);
// The values shown in Settings, including defaults for missing or invalid values.
[[nodiscard]] QVariantMap pluginSettingValues(const Plugin& plugin);
// Every one of the plugin's, by key, as a run is given them.
[[nodiscard]] QJsonObject pluginSettings(const Plugin& plugin);
// Read both settings files once per reload, opening secrets only if requested.
[[nodiscard]] std::map<QString, QJsonObject> pluginSettings(const std::vector<Plugin>& plugins);

// What a plugin is told about the tracks it is run for.
struct PluginTrack {
    std::string path;
    std::string title;
    std::string artist;
    std::string album;
    std::string album_artist;
    std::string date;
    std::string track_number;
};

struct PluginEngine {
    QString name;
    QString address;
    bool here{true};
};

// Actions and triggers both receive the source library's engine and roots.
struct PluginLibrary {
    PluginEngine engine;
    std::vector<std::string> music_folders;
};

// The tracks as albums -- by album artist, album and date, else by folder --
// each with its folder and that folder relative to the music folder it is
// in. Pure, for tests.
struct PluginAlbum {
    std::string artist;
    std::string album;
    std::string date;
    std::string music_folder;
    std::string folder;
    std::string relative_folder;
    std::vector<PluginTrack> tracks;
};
[[nodiscard]] std::vector<PluginAlbum> pluginAlbums(std::vector<PluginTrack> tracks,
                                                    const std::vector<std::string>& music_folders);

// The JSON a run is given on stdin, its settings among it.
[[nodiscard]] QByteArray pluginInput(const PluginAction& action, const PluginEngine& engine,
                                     const std::vector<PluginAlbum>& albums,
                                     const std::vector<std::string>& music_folders,
                                     const QJsonObject& settings = {});

// The JSON a trigger's run is given: what started it, the engine holding the
// library, its music folders, the plugin's settings -- and, for albums come
// in, the albums, as an action is given them.
[[nodiscard]] QByteArray pluginTriggerInput(const PluginTrigger& trigger, PluginTrigger::When when,
                                            const PluginEngine& engine,
                                            const std::vector<PluginAlbum>& albums,
                                            const std::vector<std::string>& music_folders,
                                            const QJsonObject& settings);

// What a `list` action answers: a heading and rows, each of text, a detail
// and a link -- the parts Melody draws, none of the plugin's own.
struct PluginList {
    struct Item {
        QString text;
        QString detail;
        // http or https only; empty, none.
        QString url;
    };
    QString title;
    std::vector<Item> items;
};
// Its output read, or why it cannot be.
[[nodiscard]] std::optional<PluginList> parsePluginList(const QByteArray& json, QString* problem);

// What a panel answers -- a heading and parts, each Melody's to
// draw: a heading, a paragraph, an item (text, detail beneath, a link), an
// image (a file the plugin keeps, a link on it) or a link alone -- links side
// by side are drawn as a row of small buttons, what each is about their tip.
struct PluginPanelContent {
    // How a button is drawn -- the one to press in the accent, an
    // ordinary one, or a quiet one that keeps out of the way (Stop, Remove).
    enum class Role : std::uint8_t { normal, primary, quiet };
    // A button a panel's program answers, run again when it is
    // pressed: `action` and `value` are what it is told.
    struct Button {
        QString text;
        QString action;
        QString value;
        // Drawn as chosen -- a vote of one's own or active filter.
        bool on{false};
        Role role{Role::normal};
        // A page it opens instead -- http, https or melody.
        QString url;
        // Text copied straight to the clipboard instead of running the plugin.
        QString copy;
    };
    struct Heading {
        QString text;
    };
    struct Paragraph {
        QString text;
    };
    struct Item {
        QString text;
        QString detail;
        QString url;
        std::vector<Button> buttons;
    };
    struct Image {
        // An absolute path on this computer, or an http/https URL, with
        // optional fallback sources tried in order if the primary fails.
        QString source;
        QStringList fallbacks;
        QString caption;
        QString url;
    };
    struct Link {
        QString text;
        QString detail;
        QString url;
    };
    struct Input {
        QString key;
        QString label;
        QString value;
        QString placeholder;
        QString action;
        bool secret{false};
    };
    struct Toggle {
        QString key;
        QString label;
        QString detail;
        bool on{false};
    };
    struct ActionButton {
        QString text;
        QString action;
        QString value;
        Role role{Role::normal};
        QString url;
        QString copy;
    };
    struct Track {
        QString title;
        QString artist;
        QString detail;
        // An absolute path on this computer, or an http/https URL, with
        // optional fallback sources tried in order if the primary fails.
        QString cover;
        QStringList cover_fallbacks;
        QString url;
        bool playing{false};
        std::optional<int> progress;
        std::vector<Button> buttons;
    };
    struct Status {
        QString text;
        QString detail;
        bool live{false};
        std::vector<Button> buttons;
    };
    struct People {
        std::vector<QString> names;
    };
    struct Filters {
        std::vector<Button> buttons;
    };
    using Part = std::variant<Heading, Paragraph, Item, Image, Link, Input, Toggle, ActionButton,
                              Track, Status, People, Filters>;
    QString title;
    std::vector<Part> parts;
    // Asked again about the same after so many seconds, 1 to 60
    // -- what it shows still on its way -- while it shows.
    std::optional<int> again_after;
};
// The buttons that open another plugin's panel --
// melody://panel/<plugin>/<panel> -- left out where `there` says that panel
// is not: a plugin offers them always, and they show while it is enabled.
void leaveOutPanelsNotThere(
    PluginPanelContent& content,
    const std::function<bool(const QString& plugin, const QString& panel)>& there);
[[nodiscard]] std::optional<PluginPanelContent> parsePluginPanel(const QByteArray& json,
                                                                 QString* problem);

// A track as the library has it -- its path and every tag, named
// as queries name them (a known field folded, `musicbrainzalbumartistid`;
// another as spelled, lowercase), the values as written.
using PluginTags = std::map<std::string, std::vector<std::string>>;
struct PluginLibraryTrack {
    std::string path;
    PluginTags tags;
};
// What a panel is told of the library: the playing track's tags, and --
// for a panel that asks -- the tracks of the playing artist's albums.
struct PluginPanelLibrary {
    PluginTags tags;
    // The tracks of the artist's albums in the library -- the library's
    // engine's, whichever plays -- and its music folders, which their
    // folders are told relative to. Absent where the library could not
    // be asked.
    std::optional<std::vector<PluginLibraryTrack>> artist_tracks;
    std::vector<std::string> artist_folders;
    // The artist's albums a provider answered, for a panel that
    // asks: {"source", "albums"}.
    std::optional<QJsonObject> discography;
};
// The query that finds the albums of the artist a track's tags name: by
// album artist, else artist, and by MusicBrainz id where the tags have one.
// Empty when they name none.
[[nodiscard]] QString pluginArtistQuery(const PluginTags& tags);
// Those tracks as albums -- one for each release group, else album and
// album artist -- oldest first, with the tags every track of each shares.
[[nodiscard]] QJsonArray pluginArtistAlbums(const std::vector<PluginLibraryTrack>& tracks,
                                            const std::vector<std::string>& music_folders);

// The JSON a panel's run is given: what plays -- null when nothing does --
// its tags, the engine it plays on, the plugin's settings and, asked for,
// the artist's albums.
// What was pressed in a panel -- a button's action and value, a
// toggle as its key and "on" or "off" -- and every input's text as it stood.
struct PluginPanelAction {
    QString id;
    QString value;
    QJsonObject inputs;
    // Said with the action besides its id and value: a release chosen
    // in Melody's Identify gives the medium it is.
    QJsonObject more;
};
[[nodiscard]] QByteArray pluginPanelInput(const PluginPanel& panel, const PluginEngine& engine,
                                          const std::optional<PluginTrack>& playing,
                                          std::optional<std::int64_t> duration_ms,
                                          const std::vector<std::string>& music_folders,
                                          const QJsonObject& settings,
                                          const PluginPanelLibrary& library = {},
                                          const std::optional<PluginPanelAction>& action = {});

// melody://choose/release?panel=<plugin>/<panel>&action=<id>&artist=…&album=…
// &release=…&length=<ms>&title=…: a panel asks Melody's Identify for a
// release fitting tracks that are no files yet -- a CD's -- and is asked
// again with the one chosen, `"action": {"id", "value": <MBID>, "medium"}`.
// `length` once for each track, in order; `title` as often, or not at all.
struct PluginReleaseChoice {
    QString plugin;
    QString panel;
    QString action;
    QString artist;
    QString album;
    // A release to start on: the one the panel thinks it is.
    QString release;
    std::vector<std::int64_t> lengths_ms;
    QStringList titles;
};
[[nodiscard]] std::optional<PluginReleaseChoice> parsePluginReleaseChoice(const QUrl& link,
                                                                          QString* why);

// melody://library/{show|play|queue}?artist=…&album=…&title=…&mbid=…&fallback=…:
// a panel asks Melody to locate, play or queue an artist, album or track from
// the configured library engine, optionally falling back to an http(s) URL when
// the library does not hold it.
struct PluginLibraryLink {
    enum class Action { show, play, queue };
    Action action{Action::show};
    QString artist;
    QString album;
    QString title;
    QString artist_mbid;
    QString fallback;
};
[[nodiscard]] std::optional<PluginLibraryLink> parsePluginLibraryLink(const QUrl& link,
                                                                      QString* why);
// Candidate tkq queries for a library link, most specific first.
[[nodiscard]] QStringList pluginLibraryQueries(const PluginLibraryLink& link);

// What a status answers -- a few words, a count drawn beside them
// in the accent, and what it is about, said under the pointer. Neither
// words nor a count above 0, it is not shown.
struct PluginStatusContent {
    QString text;
    QString detail;
    int count{0};
    [[nodiscard]] bool shown() const noexcept { return !text.isEmpty() || count > 0; }
};
[[nodiscard]] std::optional<PluginStatusContent> parsePluginStatus(const QByteArray& json,
                                                                   QString* problem);
// The JSON a status's run is given: its id, the engine and the settings.
[[nodiscard]] QByteArray pluginStatusInput(const PluginStatus& status, const PluginEngine& engine,
                                           const QJsonObject& settings);

// What a lyrics provider answers: the lyrics, as LRC or plain text, and
// what it names their source; none found, nullopt. Its answer unread, why.
struct PluginLyrics {
    QString text;
    QString source;
};
[[nodiscard]] std::optional<std::optional<PluginLyrics>> parsePluginLyrics(const QByteArray& json,
                                                                           QString* problem);
// What a discography provider answers -- `{"source", "albums":
// [{"title", "id", "date", "kind", "url", "master"}]}`, checked, as it is
// told to a panel; an artist it does not know, `{}`, nullopt. Its answer
// unread, why.
[[nodiscard]] std::optional<std::optional<QJsonObject>>
parsePluginDiscography(const QByteArray& json, QString* problem);
// The JSON a provider's run is given: what it is asked to find, about what
// plays -- with the tags the library has of it, where they are known -- the
// engine and its settings.
[[nodiscard]] QByteArray pluginProviderInput(const PluginProvider& provider,
                                             const PluginEngine& engine, const PluginTrack& playing,
                                             std::optional<std::int64_t> duration_ms,
                                             const std::vector<std::string>& music_folders,
                                             const QJsonObject& settings,
                                             const PluginTags& tags = {});

struct PluginOutcome {
    bool succeeded{false};
    // What it printed, trimmed; or, when it failed, why.
    QString text;
};

// Where melody-cli lives: MELODY_CLI when set, beside Melody (or in a build
// tree's ../cli), or on PATH (including Homebrew prefixes on macOS). Empty
// when none is installed.
[[nodiscard]] QString melodyCliProgram();

// The environment a plugin process runs with: MELODY_PLUGIN_STATE_DIR,
// MELODY_PLUGIN_CACHE_DIR, MELODY_CLI when found, MELODY_SERVER /
// MELODY_PASSWORD for the engine Melody is talking to, and missing fallback
// directories appended (never prepended) to PATH.
[[nodiscard]] QProcessEnvironment
pluginProcessEnvironment(QProcessEnvironment base, const QString& state_dir,
                         const QString& cache_dir, const QString& app_dir,
                         const QString& melody_cli, const QString& engine_address = {},
                         const QString& engine_password = {});

// Runs the action once with `input`, off the UI thread, and answers on
// `context`'s: its stdout, or its failure -- a non-zero exit with what it
// said on stderr, a program not found, its time limit. Stopped when
// `context` goes.
void runPluginAction(const Plugin& plugin, const PluginAction& action, QByteArray input,
                     QObject* context, std::function<void(PluginOutcome)> done);
// The same for a panel. Deleting `context` stops it.
void runPluginPanel(const Plugin& plugin, const PluginPanel& panel, QByteArray input,
                    QObject* context, std::function<void(PluginOutcome)> done);
// And for a provider.
void runPluginProvider(const Plugin& plugin, const PluginProvider& provider, QByteArray input,
                       QObject* context, std::function<void(PluginOutcome)> done);
// And for a trigger.
void runPluginTrigger(const Plugin& plugin, const PluginTrigger& trigger, QByteArray input,
                      QObject* context, std::function<void(PluginOutcome)> done);
// And for a status.
void runPluginStatus(const Plugin& plugin, const PluginStatus& status, QByteArray input,
                     QObject* context, std::function<void(PluginOutcome)> done);

} // namespace trackknife::bench
