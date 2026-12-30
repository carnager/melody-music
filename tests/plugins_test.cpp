// SPDX-License-Identifier: GPL-3.0-only

// Plugins as actions -- their manifest, what they are told, how
// they are run, and that they stay off until enabled.

#include "trackknife/query/tkq.hpp"
#include "workspace/plugin_host.hpp"
#include "workspace/plugins.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <csignal>
#include <variant>

namespace trackknife::bench {

class PluginsTest final : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase();
    void manifestsAreReadOrRefused();
    void tracksAreToldAsAlbums();
    void anActionRunsAndSaysWhatItGot();
    void pluginsAreFoundAndStayOffUntilEnabled();
    void theExamplePluginReads();
    void aListIsReadOrRefused();
    void settingsAreReadKeptAndHandedOn();
    void richerSettingsAndDirectoriesAreHandedOn();
    void pluginHostCachesAndBoundsActions();
    void providerSearchStopsWithItsCaller();
    void panelsAreReadAndTheirAnswersToo();
    void panelsAreToldTheLibrary();
    void panelsHaveControls();
    void panelsHaveMelodysOwnParts();
    void providersAreReadAndTheirLyricsToo();
    void aDiscographyIsProvidedToAPanel();
    void buttonsToPanelsNotThereAreLeftOut();
    void triggersAreReadAndTold();
    void statusesAreReadAndTheirAnswersToo();
    void iconsAndProgressAreRead();
    void officialPluginsReadWithTheirIcons();
    void aReleaseIsChosenForAPanel();
    void libraryLinksAndAlbumCoversAreRead();
    void theScriptsPluginRunsTheCommandsSet();
    void theTogetherPluginAsksTheEngine();

  private:
    // Settings of this test's own, not in the config folder of whoever runs it.
    QTemporaryDir settings_home_;
};

namespace {

[[nodiscard]] QByteArray manifest(const QString& action) {
    return QStringLiteral(R"({"schema": 1, "name": "Album share", "description": "A link",
                             "actions": [%1]})")
        .arg(action)
        .toUtf8();
}

void writeFile(const QString& path, const QByteArray& content, const bool executable = false) {
    QDir{}.mkpath(QFileInfo{path}.absolutePath());
    QFile file{path};
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(content);
    file.close();
    if (executable) {
        file.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }
}

[[nodiscard]] PluginOutcome run(const Plugin& plugin, const auto& command,
                                const QByteArray& input) {
    std::optional<PluginOutcome> outcome;
    QObject context;
    pluginProgram(plugin, command).start(input, context, [&outcome](PluginOutcome done) {
        outcome = std::move(done);
    });
    if (!QTest::qWaitFor([&outcome] { return outcome.has_value(); }, 10'000)) {
        return PluginOutcome{.succeeded = false, .text = QStringLiteral("never answered")};
    }
    return *outcome;
}

} // namespace

void PluginsTest::initTestCase() {
    QCoreApplication::setOrganizationName(QStringLiteral("MelodyTests"));
    QCoreApplication::setApplicationName(QStringLiteral("plugins-test"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QVERIFY(settings_home_.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings_home_.path());
}

void PluginsTest::manifestsAreReadOrRefused() {
    QString problem;
    const auto plugin =
        parsePluginManifest(manifest(R"({"id": "share", "label": "Share album", "for": "albums",
                     "run": ["./share", "--quiet"], "result": "notify-and-copy", "timeout": 300})"),
                            QStringLiteral("/plugins/albumshare"), &problem);
    QVERIFY2(plugin.has_value(), qPrintable(problem));
    QCOMPARE(plugin->name, QStringLiteral("albumshare"));
    QCOMPARE(plugin->title, QStringLiteral("Album share"));
    QCOMPARE(plugin->actions.size(), std::size_t{1U});
    const auto& action = plugin->actions.front();
    QCOMPARE(action.label, QStringLiteral("Share album"));
    QVERIFY(action.scope == PluginAction::Scope::albums);
    QCOMPARE(action.run, (QStringList{QStringLiteral("./share"), QStringLiteral("--quiet")}));
    QVERIFY(action.result == PluginAction::Result::notify_and_copy);
    QCOMPARE(action.timeout_seconds, 300);

    // Defaults: an album at a time, the result as a notification, two minutes.
    const auto plain = parsePluginManifest(manifest(R"({"id": "a", "label": "A", "run": ["a"]})"),
                                           QStringLiteral("/p/x"), &problem);
    QVERIFY(plain && plain->actions.front().scope == PluginAction::Scope::albums &&
            plain->actions.front().result == PluginAction::Result::notify &&
            plain->actions.front().timeout_seconds == 120);

    // Said, not guessed at.
    const auto refused = [&problem](const QByteArray& json) {
        problem.clear();
        return !parsePluginManifest(json, QStringLiteral("/p/x"), &problem) && !problem.isEmpty();
    };
    QVERIFY(refused("not json"));
    QVERIFY(refused(R"({"schema": 2, "name": "A", "actions": []})"));
    QVERIFY(refused(R"({"schema": 1, "name": "A", "actions": [], "colour": "red"})"));
    QVERIFY(refused(manifest(R"({"id": "a", "label": "A", "run": []})")));
    QVERIFY(refused(manifest(R"({"id": "a", "label": "A", "run": ["a"], "for": "artists"})")));
    QVERIFY(refused(manifest(R"({"id": "a", "label": "A", "run": ["a"], "result": "beep"})")));
    QVERIFY(refused(manifest(R"({"id": "a", "label": "A", "run": ["a"], "timeout": 0})")));
    QVERIFY(refused(manifest(R"({"id": "a", "label": "A", "run": ["a"], "shell": true})")));
    QVERIFY(problem.contains(QStringLiteral("shell")));
}

void PluginsTest::tracksAreToldAsAlbums() {
    const std::vector<std::string> folders{"/srv/music"};
    const auto track = [](std::string path, std::string album, std::string title) {
        return PluginTrack{.path = std::move(path),
                           .title = std::move(title),
                           .artist = "Air Supply",
                           .album = std::move(album),
                           .album_artist = "Air Supply",
                           .date = "1983",
                           .track_number = "3"};
    };
    auto albums =
        pluginAlbums({track("/srv/music/Air Supply/Making Love/03.mp3", "Making Love", "The One"),
                      track("/srv/music/Air Supply/Making Love/CD2/04.mp3", "Making Love", "Lost"),
                      track("/srv/music/Air Supply/Lost/01.mp3", "Lost in Love", "Lost in Love"),
                      track("/elsewhere/loose.flac", "", "Loose")},
                     folders);
    QCOMPARE(albums.size(), std::size_t{3U});
    // Its folder: the one every track of it is in, and that within the music
    // folder -- what albumshare calls common_dir.
    QCOMPARE(albums[0].folder, std::string{"/srv/music/Air Supply/Making Love"});
    QCOMPARE(albums[0].music_folder, std::string{"/srv/music"});
    QCOMPARE(albums[0].relative_folder, std::string{"Air Supply/Making Love"});
    QCOMPARE(albums[0].tracks.size(), std::size_t{2U});
    QCOMPARE(albums[1].album, std::string{"Lost in Love"});
    // Outside the music folders: no relative folder.
    QCOMPARE(albums[2].relative_folder, std::string{});

    const PluginAction action{.id = QStringLiteral("share"),
                              .label = QStringLiteral("Share"),
                              .scope = PluginAction::Scope::albums,
                              .run = {QStringLiteral("x")},
                              .result = PluginAction::Result::notify,
                              .timeout_seconds = 5};
    const auto input = QJsonDocument::fromJson(
        pluginInput(action,
                    PluginEngine{.name = QStringLiteral("gemenon"),
                                 .address = QStringLiteral("192.168.0.200:6603"),
                                 .here = false},
                    {albums[0]}, folders));
    const auto root = input.object();
    QCOMPARE(root.value(QStringLiteral("schema")).toInt(), 1);
    QCOMPARE(root.value(QStringLiteral("action")).toString(), QStringLiteral("share"));
    const auto engine = root.value(QStringLiteral("engine")).toObject();
    QCOMPARE(engine.value(QStringLiteral("name")).toString(), QStringLiteral("gemenon"));
    QCOMPARE(engine.value(QStringLiteral("address")).toString(),
             QStringLiteral("192.168.0.200:6603"));
    QCOMPARE(engine.value(QStringLiteral("here")).toBool(true), false);
    const auto album = root.value(QStringLiteral("albums")).toArray().first().toObject();
    QCOMPARE(album.value(QStringLiteral("artist")).toString(), QStringLiteral("Air Supply"));
    QCOMPARE(album.value(QStringLiteral("album")).toString(), QStringLiteral("Making Love"));
    QCOMPARE(album.value(QStringLiteral("date")).toString(), QStringLiteral("1983"));
    QCOMPARE(album.value(QStringLiteral("relative_folder")).toString(),
             QStringLiteral("Air Supply/Making Love"));
    const auto first = album.value(QStringLiteral("tracks")).toArray().first().toObject();
    QCOMPARE(first.value(QStringLiteral("relative_path")).toString(),
             QStringLiteral("Air Supply/Making Love/03.mp3"));
    QCOMPARE(first.value(QStringLiteral("title")).toString(), QStringLiteral("The One"));
}

void PluginsTest::anActionRunsAndSaysWhatItGot() {
    QTemporaryDir folder;
    QVERIFY(folder.isValid());
    // It reads the input and answers with the album's folder within the
    // music folder; a word given makes it fail, another makes it wait.
    writeFile(folder.filePath(QStringLiteral("share")), R"sh(#!/bin/sh
input=$(cat)
case "$1" in
  fail) echo "no server configured" >&2; exit 3 ;;
  wait) sleep 5 ;;
esac
printf '%s\n' "$input" | sed -n 's/.*"relative_folder":"\([^"]*\)".*/https:\/\/example.org\/\1/p'
)sh",
              true);
    Plugin plugin{.name = QStringLiteral("albumshare"),
                  .title = QStringLiteral("Album share"),
                  .description = {},
                  .folder = folder.path(),
                  .icon = {},
                  .actions = {},
                  .panels = {},
                  .providers = {},
                  .triggers = {},
                  .statuses = {},
                  .settings = {}};
    PluginAction action{.id = QStringLiteral("share"),
                        .label = QStringLiteral("Share"),
                        .scope = PluginAction::Scope::albums,
                        .run = {QStringLiteral("./share")},
                        .result = PluginAction::Result::notify,
                        .timeout_seconds = 5};
    const auto albums = pluginAlbums({PluginTrack{.path = "/srv/music/A/B/01.flac",
                                                  .title = "T",
                                                  .artist = "A",
                                                  .album = "B",
                                                  .album_artist = "A",
                                                  .date = "2000",
                                                  .track_number = "1"}},
                                     {"/srv/music"});
    const auto input = pluginInput(action, PluginEngine{}, albums, {"/srv/music"});

    const auto shared = run(plugin, action, input);
    QVERIFY2(shared.succeeded, qPrintable(shared.text));
    QCOMPARE(shared.text, QStringLiteral("https://example.org/A/B"));

    // A failure says what it said on stderr.
    action.run = {QStringLiteral("./share"), QStringLiteral("fail")};
    const auto failed = run(plugin, action, input);
    QVERIFY(!failed.succeeded);
    QCOMPARE(failed.text, QStringLiteral("no server configured"));

    // Its time limit stops it.
    action.run = {QStringLiteral("./share"), QStringLiteral("wait")};
    action.timeout_seconds = 1;
    const auto stopped = run(plugin, action, input);
    QVERIFY(!stopped.succeeded);
    QVERIFY2(stopped.text.contains(QStringLiteral("stopped after 1 second")),
             qPrintable(stopped.text));

    // A program not there is said.
    action.run = {QStringLiteral("./missing")};
    action.timeout_seconds = 5;
    const auto missing = run(plugin, action, input);
    QVERIFY(!missing.succeeded && missing.text.contains(QStringLiteral("could not start")));
}

void PluginsTest::pluginsAreFoundAndStayOffUntilEnabled() {
    QTemporaryDir data;
    QVERIFY(data.isValid());
#ifndef __APPLE__
    // The user's data folder first, where it is XDG's.
    qunsetenv("MELODY_PLUGIN_PATH");
    qputenv("XDG_DATA_HOME", QFile::encodeName(data.path()));
    QCOMPARE(pluginFolders().value(0), data.filePath(QStringLiteral("melody/plugins")));
#endif
    // Named, those folders and no others -- none of the system's, such as an
    // installed Melody's official ones. The first's of a name wins.
    const auto base = data.filePath(QStringLiteral("mine"));
    const auto other = data.filePath(QStringLiteral("other"));
    qputenv("MELODY_PLUGIN_PATH", QFile::encodeName(base + QDir::listSeparator() + other));
    QCOMPARE(pluginFolders(), (QStringList{base, other}));
    writeFile(base + QStringLiteral("/albumshare/plugin.json"),
              manifest(R"({"id": "share", "label": "Share album", "run": ["./share"]})"));
    writeFile(base + QStringLiteral("/broken/plugin.json"), "{");
    writeFile(other + QStringLiteral("/albumshare/plugin.json"), "{");

    const auto found = discoverPlugins();
    QCOMPARE(found.size(), std::size_t{2U});
    QCOMPARE(found[0].name, QStringLiteral("albumshare"));
    QVERIFY(found[0].plugin.has_value());
    QCOMPARE(found[1].name, QStringLiteral("broken"));
    QVERIFY(!found[1].plugin && !found[1].problem.isEmpty());

    // Off until enabled; a broken one never is.
    QSettings{}.remove(QStringLiteral("plugins"));
    QVERIFY(enabledPlugins().empty());
    QSettings{}.setValue(pluginEnabledKey(QStringLiteral("albumshare")), true);
    QSettings{}.setValue(pluginEnabledKey(QStringLiteral("broken")), true);
    const auto enabled = enabledPlugins();
    QCOMPARE(enabled.size(), std::size_t{1U});
    QCOMPARE(enabled.front().name, QStringLiteral("albumshare"));
    QSettings{}.remove(QStringLiteral("plugins"));
}

// The example plugin docs/plugins.md starts from is one Melody reads.
void PluginsTest::theExamplePluginReads() {
    const QString folder = QStringLiteral(MELODY_SOURCE_DIR "/examples/plugins/copy-folder");
    QFile manifest{folder + QStringLiteral("/plugin.json")};
    QVERIFY(manifest.open(QIODevice::ReadOnly));
    QString problem;
    const auto plugin = parsePluginManifest(manifest.readAll(), folder, &problem);
    QVERIFY2(plugin.has_value(), qPrintable(problem));
    QCOMPARE(plugin->actions.size(), std::size_t{1U});
    QVERIFY(plugin->actions.front().result == PluginAction::Result::copy);
    // And it answers as the guide says.
    const auto albums = pluginAlbums({PluginTrack{.path = "/srv/music/A/B/01.flac",
                                                  .title = {},
                                                  .artist = {},
                                                  .album = "B",
                                                  .album_artist = "A",
                                                  .date = {},
                                                  .track_number = {}}},
                                     {"/srv/music"});
    const auto answered =
        run(*plugin, plugin->actions.front(),
            pluginInput(plugin->actions.front(), PluginEngine{}, albums, {"/srv/music"}));
    QVERIFY2(answered.succeeded, qPrintable(answered.text));
    QCOMPARE(answered.text, QStringLiteral("A/B"));

    // The official About panel reads, and works out the artist's albums
    // missing from the library -- from what it keeps, so asking nothing of
    // the network here.
    const QString about = QStringLiteral(MELODY_SOURCE_DIR "/plugins/about");
    QFile about_manifest{about + QStringLiteral("/plugin.json")};
    QVERIFY(about_manifest.open(QIODevice::ReadOnly));
    const auto about_panel = parsePluginManifest(about_manifest.readAll(), about, &problem);
    QVERIFY2(about_panel.has_value(), qPrintable(problem));
    QCOMPARE(about_panel->panels.size(), std::size_t{1U});
    QTemporaryDir cache;
    QVERIFY(cache.isValid());
    const auto kept = QDir{cache.path()}.filePath(QStringLiteral("melody/plugins/about"));
    QVERIFY(QDir{}.mkpath(kept));
    const auto mbid = QStringLiteral("05106775-5d45-4131-aecc-1177f813ba11");
    const auto group = QStringLiteral("fc164cde-a62d-3011-9ac8-b969a92b83cf");
    const auto id_key = QCryptographicHash::hash(QStringLiteral("testament\x1fthe legacy").toUtf8(),
                                                 QCryptographicHash::Sha1)
                            .toHex();
    writeFile(kept + QStringLiteral("/id-") + QString::fromLatin1(id_key),
              QStringLiteral(R"({"artist": "%1", "album": "%2"})").arg(mbid, group).toUtf8());
    writeFile(kept + QStringLiteral("/album-%1-en").arg(group),
              QStringLiteral(R"json({"title": "The Legacy", "artist": "Testament",
                  "kind": "Album", "date": "1987-04-21", "label": "Megaforce Worldwide",
                  "summary": "The Legacy is the debut studio album by Testament.",
                  "links": {"MusicBrainz": "https://musicbrainz.org/release-group/%1",
                            "Discogs": "https://www.discogs.com/master/67184"}})json")
                  .arg(group)
                  .toUtf8());
    writeFile(kept + QStringLiteral("/artist-told-%1-en").arg(mbid),
              QStringLiteral(R"json({"name": "Testament", "kind": "Group",
                  "where": "Berkeley, United States", "when": "since 1983",
                  "summary": "Testament is an American thrash metal band.",
                  "page": "https://en.wikipedia.org/wiki/Testament_(band)", "wikipedia_photo": "",
                  "discogs": "",
                  "links": {"Wikipedia": "https://en.wikipedia.org/wiki/Testament_(band)",
                            "MusicBrainz": "https://musicbrainz.org/artist/%1"}})json")
                  .arg(mbid)
                  .toUtf8());
    writeFile(kept + QStringLiteral("/albums2-") + mbid, QStringLiteral(R"json([
                  {"id": "%1", "title": "The Legacy", "date": "1987-04-21", "kind": "Album",
                   "url": "https://musicbrainz.org/release-group/%1"},
                  {"id": "rg-souls", "title": "Souls of Black", "date": "1990-10-01",
                   "kind": "Album", "url": "https://musicbrainz.org/release-group/rg-souls"},
                  {"id": "rg-trial", "title": "Trial by Fire", "date": "1988", "kind": "EP",
                   "url": "https://musicbrainz.org/release-group/rg-trial", "master": "777"},
                  {"id": "rg-new", "title": "The New Order", "date": "1988-05-05",
                   "kind": "Album", "url": "https://musicbrainz.org/release-group/rg-new"}])json")
                                                             .arg(group)
                                                             .toUtf8());
    qputenv("XDG_CACHE_HOME", QFile::encodeName(cache.path()));
    // Anything asked of the network fails: what is kept answers.
    qputenv("http_proxy", "http://127.0.0.1:9");
    qputenv("https_proxy", "http://127.0.0.1:9");
    // The albums the library has: one by its release group, though the tags
    // name it otherwise; one by its title, case and punctuation aside.
    PluginPanelLibrary library;
    library.artist_tracks = std::vector<PluginLibraryTrack>{
        {.path = "/srv/music/Testament/The Legacy/01.flac",
         .tags = {{"album", {"The Legacy"}},
                  {"albumartist", {"Testament"}},
                  {"musicbrainzreleasegroupid", {group.toStdString()}}}},
        {.path = "/srv/music/Testament/Souls/01.flac",
         .tags = {{"album", {"souls of black!"}}, {"albumartist", {"Testament"}}}}};
    library.tags = {{"albumartist", {"Testament"}},
                    {"musicbrainzalbumartistid", {mbid.toStdString()}},
                    {"musicbrainzreleasegroupid", {group.toStdString()}}};
    const auto missing_input = [&](std::optional<PluginPanelAction> action) {
        return pluginPanelInput(about_panel->panels.front(), PluginEngine{},
                                PluginTrack{.path = "/srv/music/Testament/01.flac",
                                            .title = "Over the Wall",
                                            .artist = "Testament",
                                            .album = "Legacy (Remaster)",
                                            .album_artist = "Testament",
                                            .date = "1987",
                                            .track_number = "1"},
                                std::nullopt, {}, pluginSettings(*about_panel), library, action);
    };
    const auto ask_about = [&](const QByteArray& input) {
        return run(*about_panel, about_panel->panels.front(), input);
    };
    // What the missing section shows: its badges, then its albums.
    const auto shown_after = [&](std::optional<PluginPanelAction> action) {
        const auto filtered = ask_about(missing_input(std::move(action)));
        QStringList shown;
        const auto read = parsePluginPanel(filtered.text.toUtf8(), nullptr);
        if (read) {
            const auto at = std::ranges::find_if(read->parts, [](const auto& part) {
                const auto* heading = std::get_if<PluginPanelContent::Heading>(&part);
                return heading != nullptr && heading->text.startsWith(QStringLiteral("Missing"));
            });
            for (auto each = at; each != read->parts.end(); ++each) {
                if (const auto* track = std::get_if<PluginPanelContent::Track>(&*each)) {
                    shown << track->title;
                }
                if (const auto* filters = std::get_if<PluginPanelContent::Filters>(&*each)) {
                    for (const auto& badge : filters->buttons) {
                        shown << QStringLiteral("%1:%2").arg(badge.value, badge.on ? "on" : "off");
                    }
                }
            }
        }
        return shown;
    };
    // Oldest first.
    QCOMPARE(shown_after(std::nullopt),
             (QStringList{QStringLiteral("album:on"), QStringLiteral("ep:on"),
                          QStringLiteral("Trial by Fire"), QStringLiteral("The New Order")}));
    // The EPs' badge pressed: hidden -- and still, asked again without it.
    const auto ep = PluginPanelAction{
        .id = QStringLiteral("filter"), .value = QStringLiteral("ep"), .inputs = {}, .more = {}};
    QCOMPARE(shown_after(ep), (QStringList{QStringLiteral("album:on"), QStringLiteral("ep:off"),
                                           QStringLiteral("The New Order")}));
    QCOMPARE(shown_after(std::nullopt),
             (QStringList{QStringLiteral("album:on"), QStringLiteral("ep:off"),
                          QStringLiteral("The New Order")}));
    QCOMPARE(shown_after(ep),
             (QStringList{QStringLiteral("album:on"), QStringLiteral("ep:on"),
                          QStringLiteral("Trial by Fire"), QStringLiteral("The New Order")}));
    // Told the artist's albums by a provider -- dropwatch -- it
    // takes its list, not MusicBrainz's, and works out what is missing
    // against the library all the same.
    {
        auto input = QJsonDocument::fromJson(missing_input(std::nullopt)).object();
        input.insert(QStringLiteral("discography"),
                     QJsonDocument::fromJson(QStringLiteral(R"({"source": "dropwatch", "albums": [
                         {"title": "The Legacy", "id": "%1", "date": "1987-04-21",
                          "kind": "Album"},
                         {"title": "Practice What You Preach", "id": "rg-practice",
                          "date": "1989-08-08", "kind": "Album",
                          "url": "https://musicbrainz.org/release-group/rg-practice"},
                         {"title": "First Strike", "date": "1986", "kind": "EP",
                          "url": "https://www.discogs.com/master/42"}]})")
                                                 .arg(group)
                                                 .toUtf8())
                         .object());
        const auto result = ask_about(QJsonDocument{input}.toJson(QJsonDocument::Compact));
        const auto read = parsePluginPanel(result.text.toUtf8(), nullptr);
        QVERIFY2(read.has_value(), qPrintable(result.text));
        QStringList shown;
        for (const auto& part : read->parts) {
            if (const auto* track = std::get_if<PluginPanelContent::Track>(&part);
                track != nullptr && !track->playing) {
                shown << track->title + QLatin1Char(' ') + track->url;
            }
        }
        QCOMPARE(shown,
                 (QStringList{QStringLiteral("First Strike https://www.discogs.com/master/42"),
                              QStringLiteral("Practice What You Preach "
                                             "https://musicbrainz.org/release-group/"
                                             "rg-practice")}));
    }
    qunsetenv("http_proxy");
    qunsetenv("https_proxy");
}

// A panel saying so is told the playing artist's albums in the
// library, found by a query of the tags, made of the tracks found.
void PluginsTest::panelsAreToldTheLibrary() {
    const auto with = [](const QString& panel) {
        return QStringLiteral(R"({"schema": 1, "name": "Told", "panels": [%1]})")
            .arg(panel)
            .toUtf8();
    };
    QString problem;
    const auto asking = parsePluginManifest(
        with(R"({"id": "a", "label": "A", "run": ["x"], "library": ["artist-albums"]})"),
        QStringLiteral("/p/told"), &problem);
    QVERIFY2(asking.has_value(), qPrintable(problem));
    QVERIFY(asking->panels.front().artist_albums);
    const auto plain = parsePluginManifest(with(R"({"id": "a", "label": "A", "run": ["x"]})"),
                                           QStringLiteral("/p/told"), &problem);
    QVERIFY(plain.has_value() && !plain->panels.front().artist_albums);
    const auto refreshed = parsePluginManifest(
        with(R"({"id": "a", "label": "A", "run": ["x"], "refresh": ["listening-room"]})"),
        QStringLiteral("/p/told"), &problem);
    QVERIFY2(refreshed.has_value() && refreshed->panels.front().refresh_room, qPrintable(problem));
    QVERIFY(!plain->panels.front().refresh_room);
    for (const auto* broken : {R"({"id": "a", "label": "A", "run": ["x"], "library": ["all"]})",
                               R"({"id": "a", "label": "A", "run": ["x"], "refresh": ["time"]})",
                               R"({"id": "a", "label": "A", "run": ["x"],
                                   "library": "artist-albums"})"}) {
        problem.clear();
        QVERIFY2(
            !parsePluginManifest(with(QString::fromUtf8(broken)), QStringLiteral("/p"), &problem),
            broken);
        QVERIFY(!problem.isEmpty());
    }

    // The artist: the album artist, by id too; a name with a quote in it
    // quoted as queries quote; a track without an album artist its artist's.
    const auto query = pluginArtistQuery({{"albumartist", {"Guns N' \"Roses\""}},
                                          {"musicbrainzalbumartistid", {"id-1"}},
                                          {"artist", {"Slash"}}});
    QCOMPARE(query, QStringLiteral(R"(albumartist IS "Guns N' ""Roses""" OR (albumartist MISSING )"
                                   R"(AND artist IS "Guns N' ""Roses""") OR )"
                                   R"(musicbrainzalbumartistid IS "id-1")"));
    QVERIFY2(query::compile_tkq(query.toStdString()).has_value(), qPrintable(query));
    QCOMPARE(
        pluginArtistQuery({{"artist", {"Slash"}}}),
        QStringLiteral(R"(albumartist IS "Slash" OR (albumartist MISSING AND artist IS "Slash"))"));
    QVERIFY(pluginArtistQuery({{"title", {"Untitled"}}}).isEmpty());

    // One album for each release group, else album and album artist alike,
    // oldest first, with what every track of it shares.
    const auto albums = pluginArtistAlbums({{.path = "/srv/music/A/Later/01.flac",
                                             .tags = {{"album", {"Later"}},
                                                      {"albumartist", {"A"}},
                                                      {"date", {"2001"}},
                                                      {"title", {"One"}}}},
                                            {.path = "/srv/music/A/First/CD1/01.flac",
                                             .tags = {{"album", {"First"}},
                                                      {"albumartist", {"A"}},
                                                      {"date", {"1990"}},
                                                      {"musicbrainzreleasegroupid", {"rg-1"}},
                                                      {"title", {"Two"}}}},
                                            {.path = "/srv/music/A/First/CD2/01.flac",
                                             .tags = {{"album", {"First (Disc 2)"}},
                                                      {"albumartist", {"A"}},
                                                      {"date", {"1990"}},
                                                      {"musicbrainzreleasegroupid", {"rg-1"}},
                                                      {"title", {"Three"}}}},
                                            {.path = "/srv/music/A/Later/02.flac",
                                             .tags = {{"album", {"later"}},
                                                      {"artist", {"a"}},
                                                      {"date", {"2001"}},
                                                      {"title", {"Four"}}}}},
                                           {"/srv/music"});
    QCOMPARE(albums.size(), 2);
    const auto first = albums.at(0).toObject();
    QCOMPARE(first.value(QStringLiteral("album")).toString(), QStringLiteral("First"));
    QCOMPARE(first.value(QStringLiteral("tracks")).toInt(), 2);
    QCOMPARE(first.value(QStringLiteral("relative_folder")).toString(),
             QStringLiteral("A/First/CD1"));
    const auto shared = first.value(QStringLiteral("tags")).toObject();
    QCOMPARE(shared.keys(), (QStringList{QStringLiteral("albumartist"), QStringLiteral("date"),
                                         QStringLiteral("musicbrainzreleasegroupid")}));
    const auto later = albums.at(1).toObject();
    QCOMPARE(later.value(QStringLiteral("album")).toString(), QStringLiteral("Later"));
    QCOMPARE(later.value(QStringLiteral("album_artist")).toString(), QStringLiteral("A"));
    QCOMPARE(later.value(QStringLiteral("tracks")).toInt(), 2);

    // Told: the tags with what plays, the albums only to a panel that asks.
    PluginPanelLibrary library;
    library.tags = {{"musicbrainztrackid", {"t-1"}}};
    library.artist_tracks = std::vector<PluginLibraryTrack>{};
    const PluginTrack playing{.path = "/srv/music/A/Later/01.flac",
                              .title = "One",
                              .artist = "A",
                              .album = "Later",
                              .album_artist = {},
                              .date = {},
                              .track_number = {}};
    const auto told =
        QJsonDocument::fromJson(pluginPanelInput(asking->panels.front(), PluginEngine{}, playing,
                                                 std::nullopt, {}, {}, library))
            .object();
    QCOMPARE(told.value(QStringLiteral("playing"))
                 .toObject()
                 .value(QStringLiteral("tags"))
                 .toObject()
                 .value(QStringLiteral("musicbrainztrackid"))
                 .toArray()
                 .first()
                 .toString(),
             QStringLiteral("t-1"));
    QVERIFY(told.value(QStringLiteral("artist_albums")).isArray());
    const auto untold =
        QJsonDocument::fromJson(pluginPanelInput(plain->panels.front(), PluginEngine{}, playing,
                                                 std::nullopt, {}, {}, library))
            .object();
    QVERIFY(!untold.contains(QStringLiteral("artist_albums")));
}

// A panel's controls -- fields, toggles, buttons, an item's
// buttons -- read or refused, and what was pressed told with its next run.
void PluginsTest::panelsHaveControls() {
    QString problem;
    const auto panel = parsePluginPanel(R"({"title": "Room", "parts": [
        {"input": "room", "label": "Room", "value": "friday", "placeholder": "a name",
         "action": "start"},
        {"input": "password", "secret": true},
        {"toggle": "party", "label": "Party", "detail": "Friends vote", "on": true},
        {"button": "Start", "action": "start", "role": "primary"},
        {"button": "Leave", "action": "leave", "value": "now"},
        {"button": "Copy invite", "copy": "https://together.example.org/rooms/r#k"},
        {"button": "Web page", "url": "https://together.example.org/rooms/r#k", "role": "quiet"},
        {"text": "Glow", "detail": "Ana", "buttons": [
            {"text": "▲ 2", "action": "vote", "value": "7", "on": true},
            {"text": "Copy", "copy": "glow"}]}]})",
                                        &problem);
    QVERIFY2(panel.has_value(), qPrintable(problem));
    const auto& parts = panel->parts;
    QCOMPARE(parts.size(), std::size_t{8U});
    const auto* input0 = std::get_if<PluginPanelContent::Input>(&parts[0]);
    QVERIFY(input0 != nullptr && input0->key == QStringLiteral("room") &&
            input0->value == QStringLiteral("friday") && input0->action == QStringLiteral("start"));
    const auto* input1 = std::get_if<PluginPanelContent::Input>(&parts[1]);
    QVERIFY(input1 != nullptr && input1->secret);
    const auto* toggle = std::get_if<PluginPanelContent::Toggle>(&parts[2]);
    QVERIFY(toggle != nullptr && toggle->on && toggle->detail == QStringLiteral("Friends vote"));
    const auto* btn0 = std::get_if<PluginPanelContent::ActionButton>(&parts[3]);
    QVERIFY(btn0 != nullptr && btn0->role == PluginPanelContent::Role::primary &&
            btn0->action == QStringLiteral("start"));
    const auto* btn1 = std::get_if<PluginPanelContent::ActionButton>(&parts[4]);
    QVERIFY(btn1 != nullptr && btn1->role == PluginPanelContent::Role::normal &&
            btn1->value == QStringLiteral("now"));
    const auto* btn_copy = std::get_if<PluginPanelContent::ActionButton>(&parts[5]);
    QVERIFY(btn_copy != nullptr &&
            btn_copy->copy == QStringLiteral("https://together.example.org/rooms/r#k"));
    const auto* btn_url = std::get_if<PluginPanelContent::ActionButton>(&parts[6]);
    QVERIFY(btn_url != nullptr && btn_url->role == PluginPanelContent::Role::quiet &&
            btn_url->url == QStringLiteral("https://together.example.org/rooms/r#k"));
    const auto* item = std::get_if<PluginPanelContent::Item>(&parts[7]);
    QVERIFY(item != nullptr);
    QCOMPARE(item->buttons.size(), std::size_t{2U});
    QVERIFY(item->buttons[0].on && item->buttons[0].value == QStringLiteral("7"));
    QCOMPARE(item->buttons[1].copy, QStringLiteral("glow"));
    for (
        const auto* broken :
        {R"({"parts": [{"input": ""}]})", R"({"parts": [{"toggle": ""}]})",
         R"({"parts": [{"button": "Go"}]})",
         R"({"parts": [{"button": "Both", "action": "a", "copy": "b"}]})",
         R"({"parts": [{"input": "a", "colour": 1}]})",
         R"({"parts": [{"button": "Old", "action": "old", "primary": true}]})",
         R"({"parts": [{"text": "x", "buttons": [{"text": "y"}]}]})",
         R"({"parts": [{"text": "x", "buttons": [{"text": "y", "action": "a", "copy": "b"}]}]})"}) {
        QVERIFY2(!parsePluginPanel(broken, &problem), broken);
    }

    // `always`: asked with nothing playing; and what was pressed, told.
    const auto manifest = parsePluginManifest(
        R"({"schema": 1, "name": "C", "panels": [{"id": "p", "label": "P", "run": ["x"],
            "always": true}]})",
        QStringLiteral("/p/c"), &problem);
    QVERIFY2(manifest.has_value() && manifest->panels.front().always, qPrintable(problem));
    const auto told =
        QJsonDocument::fromJson(
            pluginPanelInput(
                manifest->panels.front(), PluginEngine{}, std::nullopt, std::nullopt, {}, {}, {},
                PluginPanelAction{.id = QStringLiteral("vote"),
                                  .value = QStringLiteral("7"),
                                  .inputs =
                                      QJsonObject{{QStringLiteral("room"), QStringLiteral("x")}},
                                  .more = {}}))
            .object();
    QVERIFY(told.value(QStringLiteral("playing")).isNull());
    QCOMPARE(
        told.value(QStringLiteral("action")).toObject().value(QStringLiteral("value")).toString(),
        QStringLiteral("7"));
    QCOMPARE(
        told.value(QStringLiteral("inputs")).toObject().value(QStringLiteral("room")).toString(),
        QStringLiteral("x"));
}

// Parts drawn as Melody draws its own -- a track's row, a status
// line, people -- and buttons by their role.
void PluginsTest::panelsHaveMelodysOwnParts() {
    QString problem;
    const auto panel = parsePluginPanel(R"({"parts": [
        {"track": "Time Machine", "artist": "Royal Thunder", "detail": "suggested by Ana",
         "cover": "/covers/a.jpg", "playing": true,
         "buttons": [{"text": "▲ 3", "action": "vote", "value": "7", "on": true},
                     {"text": "✕", "action": "remove", "value": "7", "role": "quiet"}]},
        {"track": "Glow", "cover": "https://coverartarchive.org/release-group/abc/front-250"},
        {"status": "Hosting", "detail": "2 listening", "live": true,
         "buttons": [{"text": "Web page", "url": "https://t.example/r", "role": "quiet"}]},
        {"people": ["Ana", " ", "Bo"]},
        {"filters": [{"text": "Albums 4", "action": "filter", "value": "album", "on": true},
                     {"text": "EPs 2", "action": "filter", "value": "ep"}]},
        {"button": "Start", "action": "start", "role": "primary"},
        {"button": "Stop", "action": "stop", "role": "quiet"}]})",
                                        &problem);
    QVERIFY2(panel.has_value(), qPrintable(problem));
    using Role = PluginPanelContent::Role;
    const auto& parts = panel->parts;
    QCOMPARE(parts.size(), std::size_t{7U});
    const auto* track0 = std::get_if<PluginPanelContent::Track>(&parts[0]);
    QVERIFY(track0 != nullptr && track0->title == QStringLiteral("Time Machine") &&
            track0->artist == QStringLiteral("Royal Thunder") && track0->playing &&
            track0->cover == QStringLiteral("/covers/a.jpg"));
    QCOMPARE(track0->buttons.size(), std::size_t{2U});
    QVERIFY(track0->buttons[0].role == Role::normal && track0->buttons[0].on);
    QVERIFY(track0->buttons[1].role == Role::quiet);
    const auto* track1 = std::get_if<PluginPanelContent::Track>(&parts[1]);
    QVERIFY(track1 != nullptr && !track1->playing && track1->artist.isEmpty() &&
            track1->cover ==
                QStringLiteral("https://coverartarchive.org/release-group/abc/front-250"));
    const auto* status = std::get_if<PluginPanelContent::Status>(&parts[2]);
    QVERIFY(status != nullptr && status->live && status->detail == QStringLiteral("2 listening"));
    // A button opening a page rather than running the plugin.
    QCOMPARE(status->buttons.size(), std::size_t{1U});
    QVERIFY(status->buttons[0].url == QStringLiteral("https://t.example/r") &&
            status->buttons[0].action.isEmpty());
    const auto* people = std::get_if<PluginPanelContent::People>(&parts[3]);
    QVERIFY(people != nullptr &&
            people->names == (std::vector<QString>{QStringLiteral("Ana"), QStringLiteral("Bo")}));
    const auto* filters = std::get_if<PluginPanelContent::Filters>(&parts[4]);
    QVERIFY(filters != nullptr && filters->buttons.size() == 2U && filters->buttons[0].on &&
            !filters->buttons[1].on && filters->buttons[1].value == QStringLiteral("ep"));
    const auto* primary_btn = std::get_if<PluginPanelContent::ActionButton>(&parts[5]);
    QVERIFY(primary_btn != nullptr && primary_btn->role == Role::primary);
    const auto* quiet_btn = std::get_if<PluginPanelContent::ActionButton>(&parts[6]);
    QVERIFY(quiet_btn != nullptr && quiet_btn->role == Role::quiet);
    for (
        const auto* broken :
        {R"({"parts": [{"track": "x", "cover": "a.jpg"}]})",
         R"({"parts": [{"track": "x", "cover": "file:///covers/a.jpg"}]})",
         R"({"parts": [{"track": "x", "cover": []}]})",
         R"({"parts": [{"track": "x", "cover": ["https://a", "https://b", "https://c", "https://d", "https://e"]}]})",
         R"({"parts": [{"image": []}]})",
         R"({"parts": [{"image": ["https://a", "relative.jpg"]}]})",
         R"({"parts": [{"track": "x", "colour": "red"}]})",
         R"({"parts": [{"button": "x", "action": "y", "role": "loud"}]})",
         R"({"parts": [{"track": "x", "buttons": [{"text": "y", "action": "z", "role": "big"}]}]})",
         R"({"parts": [{"people": "Ana"}]})", R"({"parts": [{"people": [1]}]})",
         R"({"parts": [{"filters": "Albums"}]})",
         R"({"parts": [{"filters": [{"text": "Albums"}]}]})",
         R"({"parts": [{"status": "x", "buttons": [{"text": "y", "url": "file:///etc"}]}]})",
         R"({"parts": [{"status": "x", "buttons": [{"text": "y"}]}]})",
         R"({"parts": [{"status": "x", "buttons": [{"text": "y", "action": "a",
                                                       "url": "https://x"}]}]})"}) {
        QVERIFY2(!parsePluginPanel(broken, &problem), broken);
    }
    // Image and cover accept fallback source arrays (up to 4 valid entries),
    // including engine-served `melody://artist-image?...` sources.
    const auto with_fallbacks = parsePluginPanel(
        R"({"parts": [
             {"image": ["melody://artist-image?artist=Testament", "https://upload.wikimedia.org/b.jpg"]},
             {"track": "Record",
              "cover": ["https://coverartarchive.org/release-group/1/front-250",
                        "https://i.discogs.com/thumb.jpg"]}
           ]})",
        &problem);
    QVERIFY2(with_fallbacks.has_value(), qPrintable(problem));
    QCOMPARE(with_fallbacks->parts.size(), std::size_t{2U});
    const auto& img = std::get<PluginPanelContent::Image>(with_fallbacks->parts[0]);
    QCOMPARE(img.source, QStringLiteral("melody://artist-image?artist=Testament"));
    QCOMPARE(img.fallbacks, (QStringList{QStringLiteral("https://upload.wikimedia.org/b.jpg")}));
    const auto& trk = std::get<PluginPanelContent::Track>(with_fallbacks->parts[1]);
    QCOMPARE(trk.cover, QStringLiteral("https://coverartarchive.org/release-group/1/front-250"));
    QCOMPARE(trk.cover_fallbacks, (QStringList{QStringLiteral("https://i.discogs.com/thumb.jpg")}));
}

// What a `list` action answers: a heading and rows of text, detail and a
// web link -- nothing else opened from a plugin.
void PluginsTest::aListIsReadOrRefused() {
    QString problem;
    const auto list = parsePluginList(
        R"({"title": "Testament: 2 missing", "items": [
             {"text": "The Legacy", "detail": "1987 · Album",
              "url": "https://musicbrainz.org/release-group/x"},
             {"text": "Souls of Black"}]})",
        &problem);
    QVERIFY2(list.has_value(), qPrintable(problem));
    QCOMPARE(list->title, QStringLiteral("Testament: 2 missing"));
    QCOMPARE(list->items.size(), std::size_t{2U});
    QCOMPARE(list->items[0].detail, QStringLiteral("1987 · Album"));
    QCOMPARE(list->items[1].url, QString{});
    QVERIFY(parsePluginList(R"({"items": []})", &problem).has_value());

    const auto refused = [&problem](const QByteArray& json) {
        problem.clear();
        return !parsePluginList(json, &problem) && !problem.isEmpty();
    };
    QVERIFY(refused("no json"));
    QVERIFY(refused(R"({"title": "x"})"));
    QVERIFY(refused(R"({"items": [{"detail": "no text"}]})"));
    QVERIFY(refused(R"({"items": [{"text": "a", "colour": "red"}]})"));
    QVERIFY(refused(R"({"items": [{"text": "a", "url": "file:///etc/passwd"}]})"));
    QVERIFY(problem.contains(QStringLiteral("http")));
    // A manifest may ask for a list or url result.
    QVERIFY(parsePluginManifest(R"({"schema": 1, "name": "A", "actions": [
                                    {"id": "a", "label": "A", "run": ["a"], "result": "list"}]})",
                                QStringLiteral("/p/x"), &problem)
                ->actions.front()
                .result == PluginAction::Result::list);
    QVERIFY(parsePluginManifest(R"({"schema": 1, "name": "A", "actions": [
                                    {"id": "a", "label": "A", "run": ["a"], "result": "url"}]})",
                                QStringLiteral("/p/x"), &problem)
                ->actions.front()
                .result == PluginAction::Result::url);
}

} // namespace trackknife::bench

namespace trackknife::bench {

void PluginsTest::settingsAreReadKeptAndHandedOn() {
    const auto with = [](const QString& settings) {
        return QStringLiteral(R"({"schema": 1, "name": "Watch", "actions": [{"id": "a",
                                 "label": "A", "run": ["x"]}], "settings": [%1]})")
            .arg(settings)
            .toUtf8();
    };
    QString problem;
    auto plugin = parsePluginManifest(
        with(R"({"key": "url", "label": "Address", "default": "http://localhost:8080",
                 "help": "Where it is"},
                {"key": "token", "label": "API token", "kind": "secret"},
                {"key": "verbose", "label": "Say more", "kind": "toggle", "default": true},
                {"key": "mode", "label": "Mode", "kind": "choice", "choices": ["a", "b"],
                 "default": "b"},
                {"key": "server", "label": "Server", "requires": "verbose",
                 "link": "https://example.org/watch"})"),
        QStringLiteral("/plugins/watch"), &problem);
    QVERIFY2(plugin.has_value(), qPrintable(problem));
    QCOMPARE(plugin->settings.size(), 5U);
    // An optional feature's setting, and a page about it.
    QCOMPARE(plugin->settings[4].needs, QStringLiteral("verbose"));
    QCOMPARE(plugin->settings[4].link, QStringLiteral("https://example.org/watch"));
    QVERIFY(plugin->settings[0].needs.isEmpty() && plugin->settings[0].link.isEmpty());
    QCOMPARE(plugin->settings[0].kind, PluginSetting::Kind::text);
    QCOMPARE(plugin->settings[0].help, QStringLiteral("Where it is"));
    QCOMPARE(plugin->settings[1].kind, PluginSetting::Kind::secret);
    QCOMPARE(plugin->settings[3].choices, (QStringList{QStringLiteral("a"), QStringLiteral("b")}));

    // Each kept to its shape, or refused saying why.
    for (
        const auto* broken :
        {R"({"key": "URL", "label": "x"})", R"({"key": "a", "label": ""})",
         R"({"key": "a", "label": "x"}, {"key": "a", "label": "y"})",
         R"({"key": "a", "label": "x", "kind": "secret", "default": "s"})",
         R"({"key": "a", "label": "x", "kind": "toggle", "default": "yes"})",
         R"({"key": "a", "label": "x", "kind": "choice"})",
         R"({"key": "a", "label": "x", "kind": "choice", "choices": ["b"], "default": "c"})",
         R"({"key": "a", "label": "x", "choices": ["b"]})",
         R"({"key": "a", "label": "x", "kind": "colour"})",
         R"({"key": "a", "label": "x", "hidden": true})",
         R"({"key": "a", "label": "x", "requires": "b"})",
         R"({"key": "b", "label": "x"}, {"key": "a", "label": "x", "requires": "b"})",
         R"({"key": "a", "label": "x", "requires": "b"}, {"key": "b", "label": "x", "kind": "toggle"})",
         R"({"key": "a", "label": "x", "kind": "toggle", "requires": "a"})",
         R"({"key": "a", "label": "x", "link": "ftp://example.org"})",
         R"({"key": "a", "label": "x", "link": "example.org"})", R"("a")"}) {
        problem.clear();
        QVERIFY2(
            !parsePluginManifest(with(QString::fromUtf8(broken)), QStringLiteral("/p"), &problem),
            broken);
        QVERIFY(!problem.isEmpty());
    }

    // Unset, each is its fallback.
    plugin->name = QStringLiteral("watch");
    QSettings{}.remove(QStringLiteral("plugins"));
    QFile::remove(pluginSecretsFile());
    auto told = pluginSettings(*plugin);
    QCOMPARE(told.value(QStringLiteral("url")).toString(), QStringLiteral("http://localhost:8080"));
    QVERIFY(told.value(QStringLiteral("token")).isString());
    QCOMPARE(told.value(QStringLiteral("token")).toString(), QString{});
    QCOMPARE(told.value(QStringLiteral("verbose")).toBool(false), true);
    QCOMPARE(told.value(QStringLiteral("mode")).toString(), QStringLiteral("b"));

    // Set: the secret apart, its owner's alone, never among the settings.
    QSettings{}.setValue(pluginSettingKey(QStringLiteral("watch"), QStringLiteral("url")),
                         QStringLiteral("http://nas:8080"));
    QSettings{}.setValue(pluginSettingKey(QStringLiteral("watch"), QStringLiteral("verbose")),
                         false);
    QSettings{}.setValue(pluginSettingKey(QStringLiteral("watch"), QStringLiteral("mode")),
                         QStringLiteral("gone"));
    const auto secret_key = pluginSecretKey(QStringLiteral("watch"), QStringLiteral("token"));
    QVERIFY(isPluginSecretKey(secret_key));
    QVERIFY(!isPluginSecretKey(pluginSettingKey(QStringLiteral("watch"), QStringLiteral("url"))));
    savePluginSecret(secret_key, QStringLiteral("s3cret"));
    const auto mode = QFile::permissions(pluginSecretsFile());
    QVERIFY(mode.testFlag(QFileDevice::ReadOwner) && mode.testFlag(QFileDevice::WriteOwner));
    QVERIFY(!(mode & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ReadOther |
                      QFileDevice::WriteOther)));
    QSettings{}.sync();
    QFile main{QSettings{}.fileName()};
    QVERIFY(main.open(QIODevice::ReadOnly));
    QVERIFY(!main.readAll().contains("s3cret"));
    told = pluginSettings(*plugin);
    QCOMPARE(told.value(QStringLiteral("url")).toString(), QStringLiteral("http://nas:8080"));
    QCOMPARE(told.value(QStringLiteral("token")).toString(), QStringLiteral("s3cret"));
    QCOMPARE(told.value(QStringLiteral("verbose")).toBool(true), false);
    QCOMPARE(told.value(QStringLiteral("mode")).toString(), QStringLiteral("b"));

    // A reload reads all plugins at once. A setting with the same key
    // in the next plugin has its own value, including secrets.
    auto other = *plugin;
    other.name = QStringLiteral("another");
    const auto batch = pluginSettings(std::vector<Plugin>{*plugin, other});
    QCOMPARE(batch.at(plugin->name), told);
    QCOMPARE(batch.at(other.name), pluginSettings(other));
    QCOMPARE(batch.at(other.name).value(QStringLiteral("token")).toString(), QString{});

    // Handed to a run with the rest.
    const auto input =
        QJsonDocument::fromJson(pluginInput(plugin->actions.front(), PluginEngine{}, {}, {}, told));
    QCOMPARE(input.object()
                 .value(QStringLiteral("settings"))
                 .toObject()
                 .value(QStringLiteral("token"))
                 .toString(),
             QStringLiteral("s3cret"));

    // Emptied, the secret is gone from the file.
    savePluginSecret(secret_key, {});
    QCOMPARE(pluginSettings(*plugin).value(QStringLiteral("token")).toString(), QString{});
    QSettings{}.remove(QStringLiteral("plugins"));
}

void PluginsTest::richerSettingsAndDirectoriesAreHandedOn() {
    const auto with = [](const QString& settings, const QString& triggers = {}) {
        return QStringLiteral(R"({"schema": 1, "name": "Richer", "actions": [{"id": "a",
                                 "label": "A", "run": ["./a"]}], "settings": [%1]%2})")
            .arg(settings, triggers.isEmpty()
                               ? QString{}
                               : QStringLiteral(R"(, "triggers": [%1])").arg(triggers))
            .toUtf8();
    };
    QString problem;
    auto plugin = parsePluginManifest(
        with(R"({"key": "every", "label": "Every minutes", "kind": "number",
                 "min": 0, "max": 10080, "default": 45},
                {"key": "notes", "label": "Notes", "kind": "multiline", "default": "line1\nline2"},
                {"key": "export_dir", "label": "Export folder", "kind": "folder",
                 "default": "/tmp/out"})",
             R"({"id": "tick", "on": "every", "every": "every", "run": ["./a"]})"),
        QStringLiteral("/plugins/richer"), &problem);
    QVERIFY2(plugin.has_value(), qPrintable(problem));
    QCOMPARE(plugin->settings.size(), std::size_t{3U});
    QCOMPARE(plugin->settings[0].kind, PluginSetting::Kind::number);
    QCOMPARE(plugin->settings[0].min, std::optional<int>{0});
    QCOMPARE(plugin->settings[0].max, std::optional<int>{10080});
    QCOMPARE(plugin->settings[0].fallback.toInt(), 45);
    QCOMPARE(plugin->settings[1].kind, PluginSetting::Kind::multiline);
    QCOMPARE(plugin->settings[2].kind, PluginSetting::Kind::folder);

    for (const auto* broken :
         {R"({"key": "n", "label": "N", "kind": "number", "default": "5"})",
          R"({"key": "n", "label": "N", "kind": "number", "min": 10, "max": 5})",
          R"({"key": "n", "label": "N", "kind": "number", "min": 10, "default": 5})",
          R"({"key": "n", "label": "N", "kind": "number", "max": 10, "default": 11})",
          R"({"key": "t", "label": "T", "min": 0})",
          R"({"key": "f", "label": "F", "kind": "folder", "default": 42})"}) {
        problem.clear();
        QVERIFY2(
            !parsePluginManifest(with(QString::fromUtf8(broken)), QStringLiteral("/p"), &problem),
            broken);
        QVERIFY(!problem.isEmpty());
    }

    plugin->name = QStringLiteral("richer");
    QSettings{}.remove(QStringLiteral("plugins"));
    auto told = pluginSettings(*plugin);
    QVERIFY(told.value(QStringLiteral("every")).isDouble());
    QCOMPARE(told.value(QStringLiteral("every")).toInt(), 45);
    QCOMPARE(pluginTriggerMinutes(*plugin, plugin->triggers.front()), 45);
    QCOMPARE(told.value(QStringLiteral("notes")).toString(), QStringLiteral("line1\nline2"));
    QCOMPARE(told.value(QStringLiteral("export_dir")).toString(), QStringLiteral("/tmp/out"));

    const auto every = QStringLiteral("every");
    QSettings{}.setValue(pluginSettingKey(plugin->name, every), QStringLiteral("invalid"));
    QCOMPARE(pluginSettingValues(*plugin).value(every).toInt(), 45);
    QCOMPARE(pluginSettings(*plugin).value(every).toInt(), 45);
    QCOMPARE(pluginTriggerMinutes(*plugin, plugin->triggers.front()), 45);

    // Stored number is clamped to [min, max] and reflected in trigger interval.
    QSettings{}.setValue(pluginSettingKey(QStringLiteral("richer"), QStringLiteral("every")),
                         99999);
    QCOMPARE(pluginSettingValues(*plugin).value(every).toInt(), 10080);
    QCOMPARE(pluginSettings(*plugin).value(every).toInt(), 10080);
    QCOMPARE(pluginTriggerMinutes(*plugin, plugin->triggers.front()), 10080);
    QSettings{}.setValue(pluginSettingKey(QStringLiteral("richer"), QStringLiteral("every")), 0);
    QCOMPARE(pluginTriggerMinutes(*plugin, plugin->triggers.front()), 0);
    QSettings{}.remove(QStringLiteral("plugins"));

    // Host injects state_dir/cache_dir into JSON input and MELODY_PLUGIN_*_DIR env vars.
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto folder = dir.filePath(QStringLiteral("dirs"));
    writeFile(folder + QStringLiteral("/echo"),
              R"sh(#!/bin/sh
cat > "$PWD/in.json"
printf '%s|%s\n' "$MELODY_PLUGIN_STATE_DIR" "$MELODY_PLUGIN_CACHE_DIR"
)sh",
              true);
    Plugin p;
    p.name = QStringLiteral("dirs");
    p.folder = folder;
    const PluginAction action{.id = QStringLiteral("echo"),
                              .label = QStringLiteral("Echo"),
                              .scope = PluginAction::Scope::tracks,
                              .run = {QStringLiteral("./echo")},
                              .result = PluginAction::Result::notify,
                              .timeout_seconds = 10};
    const auto out = run(p, action, pluginInput(action, PluginEngine{}, {}, {}, {}));
    QVERIFY2(out.succeeded, qPrintable(out.text));
    const auto expected_state = pluginStateDir(p.name);
    const auto expected_cache = pluginCacheDir(p.name);
    QCOMPARE(out.text, expected_state + QLatin1Char('|') + expected_cache);
    QFile in_file{folder + QStringLiteral("/in.json")};
    QVERIFY(in_file.open(QIODevice::ReadOnly));
    const auto parsed_in = QJsonDocument::fromJson(in_file.readAll()).object();
    QCOMPARE(parsed_in.value(QStringLiteral("state_dir")).toString(), expected_state);
    QCOMPARE(parsed_in.value(QStringLiteral("cache_dir")).toString(), expected_cache);

    // pluginProcessEnvironment appends (never prepends) missing fallback dirs
    // to PATH and exports MELODY_CLI; existing PATH order stays untouched.
    {
        QProcessEnvironment base;
        base.insert(QStringLiteral("PATH"),
                    QStringList{QStringLiteral("/custom/bin"), QStringLiteral("/usr/bin")}.join(
                        QDir::listSeparator()));
        const auto linux_like = pluginProcessEnvironment(
            base, expected_state, expected_cache, QStringLiteral("/usr/bin"),
            QStringLiteral("/usr/bin/melody-cli"), {}, {}, QStringLiteral("http://server:5000"));
        QCOMPARE(linux_like.value(QStringLiteral("MELODY_MUSICBRAINZ")),
                 QStringLiteral("http://server:5000"));
        QCOMPARE(linux_like.value(QStringLiteral("MELODY_CLI")),
                 QStringLiteral("/usr/bin/melody-cli"));
        const auto linux_path =
            linux_like.value(QStringLiteral("PATH")).split(QDir::listSeparator());
        QCOMPARE(linux_path.indexOf(QStringLiteral("/custom/bin")), 0);
        QCOMPARE(linux_path.indexOf(QStringLiteral("/usr/bin")), 1);
        QCOMPARE(linux_path.count(QStringLiteral("/usr/bin")), 1);

        const auto bundle_like = pluginProcessEnvironment(
            base, expected_state, expected_cache,
            QStringLiteral("/Applications/Melody.app/Contents/MacOS"),
            QStringLiteral("/Applications/Melody.app/Contents/MacOS/melody-cli"));
        const auto bundle_path =
            bundle_like.value(QStringLiteral("PATH")).split(QDir::listSeparator());
        QCOMPARE(bundle_path.indexOf(QStringLiteral("/custom/bin")), 0);
        QCOMPARE(bundle_path.indexOf(QStringLiteral("/usr/bin")), 1);
        QCOMPARE(bundle_path.indexOf(QStringLiteral("/Applications/Melody.app/Contents/MacOS")), 2);
    }

    // "run": ["melody-cli", ...] resolves through MELODY_CLI even when
    // melody-cli is not on PATH, and receives MELODY_SERVER / MELODY_PASSWORD.
    {
        const auto fake_cli_dir = dir.filePath(QStringLiteral("private-cli"));
        const auto fake_cli = fake_cli_dir + QStringLiteral("/melody-cli");
        writeFile(fake_cli,
                  "#!/bin/sh\nprintf 'cli:%s|%s|%s\\n' \"$1\" \"$MELODY_SERVER\" "
                  "\"$MELODY_PASSWORD\"\n",
                  true);
        const bool had_cli = qEnvironmentVariableIsSet("MELODY_CLI");
        const auto old_cli = qEnvironmentVariable("MELODY_CLI");
        qputenv("MELODY_CLI", fake_cli.toUtf8());
        QSettings{}.setValue(QStringLiteral("engine/password"), QStringLiteral("shared-secret"));
        const PluginAction cli_action{
            .id = QStringLiteral("cli"),
            .label = QStringLiteral("CLI"),
            .scope = PluginAction::Scope::tracks,
            .run = {QStringLiteral("melody-cli"), QStringLiteral("status")},
            .result = PluginAction::Result::notify,
            .timeout_seconds = 10};
        const PluginEngine remote_engine{.name = QStringLiteral("nas"),
                                         .address = QStringLiteral("192.168.1.111:6603"),
                                         .here = false};
        const auto cli_out = run(p, cli_action, pluginInput(cli_action, remote_engine, {}, {}, {}));
        QSettings{}.remove(QStringLiteral("engine/password"));
        if (had_cli) {
            qputenv("MELODY_CLI", old_cli.toUtf8());
        } else {
            qunsetenv("MELODY_CLI");
        }
        QVERIFY2(cli_out.succeeded, qPrintable(cli_out.text));
        QCOMPARE(cli_out.text, QStringLiteral("cli:status|192.168.1.111:6603|shared-secret"));
    }

#ifdef Q_OS_UNIX
    // Cancelling via context destruction tears down the entire process group
    // (including grandchild subprocesses) without blocking the caller.
    const auto pid_file = dir.filePath(QStringLiteral("child.pid"));
    writeFile(folder + QStringLiteral("/hang"),
              QStringLiteral(R"sh(#!/bin/sh
sleep 30 &
echo $! > '%1.tmp' && mv '%1.tmp' '%1'
wait
)sh")
                  .arg(pid_file)
                  .toUtf8(),
              true);
    const PluginAction hang{.id = QStringLiteral("hang"),
                            .label = QStringLiteral("Hang"),
                            .scope = PluginAction::Scope::tracks,
                            .run = {QStringLiteral("./hang")},
                            .result = PluginAction::Result::none,
                            .timeout_seconds = 30};
    auto context = std::make_unique<QObject>();
    bool called = false;
    pluginProgram(p, hang).start(pluginInput(hang, PluginEngine{}, {}, {}, {}), *context,
                                 [&called](PluginOutcome) { called = true; });
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(pid_file) && QFileInfo{pid_file}.size() > 0, 5'000);
    QFile pid_in{pid_file};
    QVERIFY(pid_in.open(QIODevice::ReadOnly));
    const auto child_pid = static_cast<pid_t>(pid_in.readAll().trimmed().toLongLong());
    QVERIFY(child_pid > 0);
    context.reset();
    const auto gone = [](const pid_t pid) {
        if (::kill(pid, 0) != 0) {
            return true;
        }
#ifdef Q_OS_LINUX
        // In containers whose PID 1 does not reap orphans, a killed grandchild
        // remains a zombie ('Z') for which kill(pid, 0) still returns 0.
        QFile status{QStringLiteral("/proc/%1/status").arg(pid)};
        if (!status.open(QIODevice::ReadOnly)) {
            return true;
        }
        for (const auto& line : status.readAll().split('\n')) {
            if (line.startsWith("State:")) {
                const auto state = line.mid(6).trimmed();
                if (state.startsWith('Z') || state.startsWith('X')) {
                    return true;
                }
            }
        }
#endif
        return false;
    };
    QTRY_VERIFY_WITH_TIMEOUT(gone(child_pid), 5'000);
    QVERIFY(!called);
#endif
}

void PluginsTest::pluginHostCachesAndBoundsActions() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto root = dir.filePath(QStringLiteral("plugins"));
    const auto folder = root + QStringLiteral("/bounded");
    writeFile(folder + QStringLiteral("/plugin.json"),
              R"({"schema": 1, "name": "Bounded",
                  "settings": [{"key": "tag", "label": "Tag", "default": "v1"}],
                  "actions": [{"id": "go", "label": "Go", "run": ["./go"]}],
                  "providers": [{"id": "lyr", "provides": "lyrics", "run": ["./go"]}]})");
    const auto active_dir = dir.filePath(QStringLiteral("active"));
    const auto peak_file = dir.filePath(QStringLiteral("peak"));
    QVERIFY(QDir{}.mkpath(active_dir));
    writeFile(folder + QStringLiteral("/go"),
              QStringLiteral(R"sh(#!/bin/sh
f='%1'/$$
: > "$f"
n=$(ls -1 '%1' | wc -l)
printf '%s\n' "$n" >> '%2'
sleep 0.25
rm -f "$f"
echo ok
)sh")
                  .arg(active_dir, peak_file)
                  .toUtf8(),
              true);

    const auto previous_path = qgetenv("MELODY_PLUGIN_PATH");
    qputenv("MELODY_PLUGIN_PATH", QFile::encodeName(root));
    QSettings{}.setValue(pluginEnabledKey(QStringLiteral("bounded")), true);

    PluginHost host{nullptr, 2};
    host.reload();
    QCOMPARE(host.enabledPlugins().size(), std::size_t{1U});
    const auto* plugin = host.plugin(QStringLiteral("bounded"));
    QVERIFY(plugin != nullptr);
    QCOMPARE(host.settingsFor(*plugin).value(QStringLiteral("tag")).toString(),
             QStringLiteral("v1"));
    QCOMPARE(host.providersFor(QStringLiteral("lyrics")).size(), std::size_t{1U});
    QVERIFY(host.providersFor(QStringLiteral("discography")).empty());

    // Settings stay cached until reload().
    QSettings{}.setValue(pluginSettingKey(QStringLiteral("bounded"), QStringLiteral("tag")),
                         QStringLiteral("v2"));
    QCOMPARE(host.settingsFor(*plugin).value(QStringLiteral("tag")).toString(),
             QStringLiteral("v1"));
    host.reload();
    plugin = host.plugin(QStringLiteral("bounded"));
    QVERIFY(plugin != nullptr);
    QCOMPARE(host.settingsFor(*plugin).value(QStringLiteral("tag")).toString(),
             QStringLiteral("v2"));

    // Enqueue 5 actions with concurrency limit 2 -> at most 2 run simultaneously, all 5 finish.
    QObject context;
    int finished = 0;
    const auto& action = host.plugin(QStringLiteral("bounded"))->actions.front();
    for (int i = 0; i < 5; ++i) {
        host.enqueueAction(*host.plugin(QStringLiteral("bounded")), action,
                           pluginInput(action, PluginEngine{}, {}, {}, {}), context,
                           [&finished](PluginOutcome outcome) {
                               QVERIFY2(outcome.succeeded, qPrintable(outcome.text));
                               ++finished;
                           });
    }
    QCOMPARE(host.activeActionCount(), 2);
    QCOMPARE(host.queuedActionCount(), 3);
    QTRY_COMPARE_WITH_TIMEOUT(finished, 5, 10'000);
    QCOMPARE(host.activeActionCount(), 0);
    QCOMPARE(host.queuedActionCount(), 0);

    QFile peak{peak_file};
    QVERIFY(peak.open(QIODevice::ReadOnly));
    int max_seen = 0;
    for (const auto& line : peak.readAll().trimmed().split('\n')) {
        max_seen = std::max(max_seen, line.trimmed().toInt());
    }
    QVERIFY2(max_seen <= 2 && max_seen >= 1, qPrintable(QString::number(max_seen)));

    // Cancellation frees occupied slots immediately and skips queued work for
    // the same context. The next live request still gets its answer.
    {
        QObject cancelled;
        for (int i = 0; i < 3; ++i) {
            host.enqueueAction(*plugin, action, {}, cancelled,
                               [](PluginOutcome) { QFAIL("cancelled action answered"); });
        }
        host.enqueueAction(*plugin, action, {}, context, [&finished](PluginOutcome answer) {
            QVERIFY(answer.succeeded);
            ++finished;
        });
        QCOMPARE(host.queuedActionCount(), 2);
    }
    QCOMPARE(host.activeActionCount(), 1);
    QCOMPARE(host.queuedActionCount(), 0);
    QTRY_COMPARE(finished, 6);
    QCOMPARE(host.activeActionCount(), 0);

    QSettings{}.remove(QStringLiteral("plugins"));
    if (previous_path.isEmpty()) {
        qunsetenv("MELODY_PLUGIN_PATH");
    } else {
        qputenv("MELODY_PLUGIN_PATH", previous_path);
    }
}

void PluginsTest::providerSearchStopsWithItsCaller() {
    QTemporaryDir folder;
    QVERIFY(folder.isValid());
    writeFile(folder.filePath(QStringLiteral("empty")), "#!/bin/sh\ncat >/dev/null\necho '{}'\n",
              true);
    QString problem;
    const auto plugin = parsePluginManifest(
        R"({"schema":1,"name":"Search","providers":[
          {"id":"one","provides":"discography","run":["./empty"]},
          {"id":"two","provides":"discography","run":["./empty"]}]})",
        folder.path(), &problem);
    QVERIFY2(plugin, qPrintable(problem));
    std::deque<PluginHost::Provided> providers;
    for (const auto& provider : plugin->providers) {
        providers.push_back({.plugin = *plugin, .provider = provider});
    }
    PluginHost host;
    auto context = std::make_unique<QObject>();
    QStringList asked;
    bool exhausted = false;
    PluginHost::ProviderQuery query;
    query.input = [&asked](const PluginHost::Provided& provider, const QJsonObject&) {
        asked << provider.provider.id;
        return QByteArray("{}");
    };
    query.accept = [](const QString&, const PluginOutcome&) { return false; };
    query.exhausted = [&exhausted] { exhausted = true; };
    host.askProviders(providers, *context, query);
    QTRY_VERIFY(exhausted);
    QCOMPARE(asked, (QStringList{QStringLiteral("one"), QStringLiteral("two")}));

    // The first reply can close the panel before the next provider starts.
    asked.clear();
    exhausted = false;
    query.accept = [&context](const QString&, const PluginOutcome&) {
        context.reset();
        return false;
    };
    host.askProviders(providers, *context, query);
    QTRY_VERIFY(!context);
    QCOMPARE(asked, QStringList{QStringLiteral("one")});
    QVERIFY(!exhausted);
}

// A panel in a manifest, the answer it gives, and what it is told.
void PluginsTest::panelsAreReadAndTheirAnswersToo() {
    QString problem;
    const auto plugin = parsePluginManifest(
        R"({"schema": 1, "name": "About", "panels": [{"id": "artist", "label": "Artist",
            "run": ["./about"], "timeout": 20}]})",
        QStringLiteral("/plugins/about"), &problem);
    QVERIFY2(plugin.has_value(), qPrintable(problem));
    QVERIFY(plugin->actions.empty());
    QCOMPARE(plugin->panels.size(), 1U);
    QCOMPARE(plugin->panels.front().label, QStringLiteral("Artist"));
    QCOMPARE(plugin->panels.front().timeout_seconds, 20);
    for (const auto* broken :
         {R"({"schema": 1, "name": "A"})", R"({"schema": 1, "name": "A", "panels": []})",
          R"({"schema": 1, "name": "A", "panels": [{"id": "p", "label": "P"}]})",
          R"({"schema": 1, "name": "A", "panels": [{"id": "p", "label": "P", "run": ["x"],
              "for": "selection"}]})",
          R"({"schema": 1, "name": "A", "panels": [{"id": "p", "label": "P", "run": ["x"]},
              {"id": "p", "label": "Q", "run": ["x"]}]})",
          R"({"schema": 1, "name": "A", "panels": [{"id": "p", "label": "P", "run": ["x"],
              "timeout": 900}]})"}) {
        problem.clear();
        QVERIFY2(!parsePluginManifest(broken, QStringLiteral("/p"), &problem), broken);
        QVERIFY(!problem.isEmpty());
    }

    // Its answer: parts Melody draws, each named by its one key.
    const auto content = parsePluginPanel(
        R"({"title": "Testament", "parts": [{"heading": "About"},
            {"paragraph": "Thrash from Berkeley."},
            {"text": "The Legacy", "detail": "1987", "url": "https://example.org/1"},
            {"image": "/tmp/cover.jpg", "caption": "Live", "url": "https://example.org/2"},
            {"image": "https://example.org/photo.jpg", "caption": "Remote"},
            {"link": "Discogs", "detail": "The Legacy", "url": "https://example.org/3"}]})",
        &problem);
    QVERIFY2(content.has_value(), qPrintable(problem));
    QCOMPARE(content->title, QStringLiteral("Testament"));
    QCOMPARE(content->parts.size(), 6U);
    QVERIFY(std::holds_alternative<PluginPanelContent::Heading>(content->parts[0]));
    QVERIFY(std::holds_alternative<PluginPanelContent::Paragraph>(content->parts[1]));
    const auto* item = std::get_if<PluginPanelContent::Item>(&content->parts[2]);
    QVERIFY(item != nullptr && item->detail == QStringLiteral("1987"));
    const auto* local_img = std::get_if<PluginPanelContent::Image>(&content->parts[3]);
    QVERIFY(local_img != nullptr && local_img->source == QStringLiteral("/tmp/cover.jpg") &&
            local_img->caption == QStringLiteral("Live"));
    const auto* remote_img = std::get_if<PluginPanelContent::Image>(&content->parts[4]);
    QVERIFY(remote_img != nullptr &&
            remote_img->source == QStringLiteral("https://example.org/photo.jpg") &&
            remote_img->caption == QStringLiteral("Remote"));
    // A link alone: drawn among its neighbours as a small button.
    const auto* link = std::get_if<PluginPanelContent::Link>(&content->parts[5]);
    QVERIFY(link != nullptr && link->text == QStringLiteral("Discogs") &&
            link->detail == QStringLiteral("The Legacy"));
    QVERIFY(parsePluginPanel(R"({"parts": []})", &problem).has_value());
    for (const auto* broken :
         {R"({"title": "x"})", R"({"parts": [{"heading": "a", "url": "https://x"}]})",
          R"({"parts": [{"quote": "a"}]})", R"({"parts": [{"image": "cover.jpg"}]})",
          R"({"parts": [{"image": "file:///tmp/cover.jpg"}]})",
          R"({"parts": [{"text": "a", "url": "file:///etc/passwd"}]})",
          R"({"parts": [{"link": "a"}]})", R"({"parts": [{"link": "a", "url": "file:///x"}]})",
          R"({"parts": [], "html": "<b>"})", "["}) {
        problem.clear();
        QVERIFY2(!parsePluginPanel(broken, &problem), broken);
        QVERIFY(!problem.isEmpty());
    }

    // Asked to be asked again, after whole seconds, 1 to 60.
    {
        QString why;
        const auto again =
            parsePluginPanel(R"({"title": "x", "parts": [], "again_after": 3})", &why);
        QVERIFY2(again.has_value(), qPrintable(why));
        QCOMPARE(again->again_after, std::optional<int>{3});
        QVERIFY(!parsePluginPanel(R"({"parts": []})", &why)->again_after.has_value());
        for (const auto* wrong :
             {R"({"parts": [], "again_after": 0})", R"({"parts": [], "again_after": 61})",
              R"({"parts": [], "again_after": 1.5})", R"({"parts": [], "again_after": "2"})"}) {
            QVERIFY2(!parsePluginPanel(wrong, &why).has_value(), wrong);
            QVERIFY(why.contains(QStringLiteral("again_after")));
        }
    }

    // What it is told: what plays, within its music folder, and its settings.
    const auto told = QJsonDocument::fromJson(pluginPanelInput(
        plugin->panels.front(),
        PluginEngine{.name = QStringLiteral("gemenon"), .address = {}, .here = true},
        PluginTrack{.path = "/srv/music/Testament/1987 The Legacy/01.flac",
                    .title = "Over the Wall",
                    .artist = "Testament",
                    .album = "The Legacy",
                    .album_artist = "Testament",
                    .date = "1987",
                    .track_number = "1"},
        250'000, {"/srv/music"}, QJsonObject{{QStringLiteral("lang"), QStringLiteral("en")}}));
    const auto root = told.object();
    QCOMPARE(root.value(QStringLiteral("panel")).toString(), QStringLiteral("artist"));
    const auto playing = root.value(QStringLiteral("playing")).toObject();
    QCOMPARE(playing.value(QStringLiteral("artist")).toString(), QStringLiteral("Testament"));
    QCOMPARE(playing.value(QStringLiteral("relative_path")).toString(),
             QStringLiteral("Testament/1987 The Legacy/01.flac"));
    QCOMPARE(playing.value(QStringLiteral("duration_ms")).toInteger(), 250'000);
    QCOMPARE(root.value(QStringLiteral("settings")).toObject().value(QStringLiteral("lang")),
             QJsonValue{QStringLiteral("en")});
    const auto nothing = QJsonDocument::fromJson(pluginPanelInput(
        plugin->panels.front(), PluginEngine{}, std::nullopt, std::nullopt, {}, {}));
    QVERIFY(nothing.object().value(QStringLiteral("playing")).isNull());
}

// A lyrics provider in a manifest, what it is told and what it
// answers -- and the official one, answering from what it keeps.
void PluginsTest::providersAreReadAndTheirLyricsToo() {
    QString problem;
    const auto plugin = parsePluginManifest(
        R"({"schema": 1, "name": "Words", "providers": [{"id": "lyrics", "provides": "lyrics",
            "run": ["./words"], "timeout": 20}]})",
        QStringLiteral("/plugins/words"), &problem);
    QVERIFY2(plugin.has_value(), qPrintable(problem));
    QCOMPARE(plugin->providers.size(), 1U);
    QCOMPARE(plugin->providers.front().provides, QStringLiteral("lyrics"));
    QCOMPARE(plugin->providers.front().timeout_seconds, 20);
    for (const auto* broken :
         {R"({"schema": 1, "name": "W", "providers": [{"id": "l", "provides": "covers",
             "run": ["x"]}]})",
          R"({"schema": 1, "name": "W", "providers": [{"id": "l", "provides": "lyrics"}]})",
          R"({"schema": 1, "name": "W", "providers": [{"id": "l", "provides": "lyrics",
              "run": ["x"], "timeout": 500}]})",
          R"({"schema": 1, "name": "W", "providers": [{"id": "l", "provides": "lyrics",
              "run": ["x"], "when": "always"}]})"}) {
        problem.clear();
        QVERIFY2(!parsePluginManifest(broken, QStringLiteral("/p"), &problem), broken);
        QVERIFY(!problem.isEmpty());
    }

    const auto found =
        parsePluginLyrics(R"({"lyrics": "[00:01.00]One", "source": "LRCLIB"})", &problem);
    QVERIFY(found && *found);
    QCOMPARE((*found)->text, QStringLiteral("[00:01.00]One"));
    QCOMPARE((*found)->source, QStringLiteral("LRCLIB"));
    const auto none = parsePluginLyrics(R"({"lyrics": null})", &problem);
    QVERIFY(none && !*none);
    QVERIFY(parsePluginLyrics(R"({"lyrics": "  "})", &problem).value_or(std::nullopt) ==
            std::nullopt);
    for (const auto* broken :
         {R"({})", R"({"lyrics": 3})", R"({"lyrics": null, "html": 1})", "x"}) {
        problem.clear();
        QVERIFY2(!parsePluginLyrics(broken, &problem), broken);
        QVERIFY(!problem.isEmpty());
    }
    const auto told =
        QJsonDocument::fromJson(pluginProviderInput(plugin->providers.front(), PluginEngine{},
                                                    PluginTrack{.path = "/srv/music/A/01.flac",
                                                                .title = "Samson",
                                                                .artist = "Regina Spektor",
                                                                .album = "Begin to Hope",
                                                                .album_artist = {},
                                                                .date = {},
                                                                .track_number = {}},
                                                    190'000, {"/srv/music"}, {}));
    QCOMPARE(told.object().value(QStringLiteral("provide")).toString(), QStringLiteral("lyrics"));
    QCOMPARE(
        told.object().value(QStringLiteral("playing")).toObject().value(QStringLiteral("title")),
        QJsonValue{QStringLiteral("Samson")});

    // The official LRCLIB provider reads, and answers from what it keeps.
    const QString lrclib = QStringLiteral(MELODY_SOURCE_DIR "/plugins/lrclib");
    QFile manifest{lrclib + QStringLiteral("/plugin.json")};
    QVERIFY(manifest.open(QIODevice::ReadOnly));
    const auto official = parsePluginManifest(manifest.readAll(), lrclib, &problem);
    QVERIFY2(official.has_value(), qPrintable(problem));
    QCOMPARE(official->providers.size(), 1U);
    QTemporaryDir cache;
    QVERIFY(cache.isValid());
    const auto kept = QDir{cache.path()}.filePath(QStringLiteral("melody/plugins/lrclib"));
    QVERIFY(QDir{}.mkpath(kept));
    const auto key = QCryptographicHash::hash(
                         QStringList{QStringLiteral("regina spektor"), QStringLiteral("samson"),
                                     QStringLiteral("begin to hope"), QStringLiteral("190")}
                             .join(QChar{0x1f})
                             .toUtf8(),
                         QCryptographicHash::Sha1)
                         .toHex();
    writeFile(kept + QLatin1Char('/') + QString::fromLatin1(key),
              R"({"lyrics": "[00:12.00]You are my sweetest downfall"})");
    qputenv("XDG_CACHE_HOME", QFile::encodeName(cache.path()));
    const auto answered = run(*official, official->providers.front(),
                              pluginProviderInput(official->providers.front(), PluginEngine{},
                                                  PluginTrack{.path = "/srv/music/A/01.flac",
                                                              .title = "Samson",
                                                              .artist = "Regina Spektor",
                                                              .album = "Begin to Hope",
                                                              .album_artist = {},
                                                              .date = {},
                                                              .track_number = {}},
                                                  190'000, {}, {}));
    QVERIFY2(answered.succeeded, qPrintable(answered.text));
    const auto lyrics = parsePluginLyrics(answered.text.toUtf8(), &problem);
    QVERIFY2(lyrics && *lyrics, qPrintable(problem));
    QCOMPARE((*lyrics)->text, QStringLiteral("[00:12.00]You are my sweetest downfall"));
    QCOMPARE((*lyrics)->source, QStringLiteral("LRCLIB"));
}

// A status entry read, every key checked; its answer -- words,
// a count, a detail -- read or refused; what its run is told.
void PluginsTest::statusesAreReadAndTheirAnswersToo() {
    QString problem;
    const auto read = [&problem](const QString& status, const QString& settings = {}) {
        problem.clear();
        return parsePluginManifest(
            QStringLiteral(R"({"schema": 1, "name": "News", "panels": [{"id": "releases",
                              "label": "New releases", "run": ["./news"]}],
                              "status": [%1]%2})")
                .arg(status, settings.isEmpty()
                                 ? QString{}
                                 : QStringLiteral(R"(, "settings": [%1])").arg(settings))
                .toUtf8(),
            QStringLiteral("/plugins/news"), &problem);
    };
    const auto plugin = read(QStringLiteral(R"({"id": "new", "run": ["./news", "status"],
                                "every": 30, "panel": "releases", "timeout": 10},
                               {"id": "quiet", "run": ["./quiet"]})"));
    QVERIFY2(plugin.has_value(), qPrintable(problem));
    QCOMPARE(plugin->statuses.size(), std::size_t{2U});
    const auto& news = plugin->statuses.front();
    QCOMPARE(news.run, (QStringList{QStringLiteral("./news"), QStringLiteral("status")}));
    QCOMPARE(news.panel, QStringLiteral("releases"));
    QCOMPARE(news.timeout_seconds, 10);
    QCOMPARE(pluginStatusMinutes(*plugin, news), 30);
    const auto& quiet = plugin->statuses.back();
    QVERIFY(quiet.panel.isEmpty());
    QCOMPARE(quiet.timeout_seconds, 30);
    QCOMPARE(pluginStatusMinutes(*plugin, quiet), 0);
    // A status alone is a plugin.
    QVERIFY2(parsePluginManifest(
                 R"({"schema": 1, "name": "N", "status": [{"id": "s", "run": ["./s"]}]})",
                 QStringLiteral("/plugins/n"), &problem),
             qPrintable(problem));
    // Its interval a setting's.
    const auto every =
        read(QStringLiteral(R"({"id": "s", "run": ["./s"], "every": "minutes"})"),
             QStringLiteral(R"({"key": "minutes", "label": "Minutes", "default": "15"})"));
    QVERIFY2(every.has_value(), qPrintable(problem));
    QCOMPARE(pluginStatusMinutes(*every, every->statuses.front()), 15);

    for (const auto* wrong : {
             R"({"id": "s"})",
             R"({"run": ["./s"]})",
             R"({"id": "s", "run": ["./s"], "colour": "red"})",
             R"({"id": "s", "run": ["./s"], "panel": "elsewhere"})",
             R"({"id": "s", "run": ["./s"], "every": 0})",
             R"({"id": "s", "run": ["./s"], "every": "nothing"})",
             R"({"id": "s", "run": ["./s"], "timeout": 600})",
             R"({"id": "s", "run": ["./s"]}, {"id": "s", "run": ["./t"]})",
         }) {
        QVERIFY2(!read(QString::fromUtf8(wrong)).has_value(), wrong);
        QVERIFY2(problem.contains(QStringLiteral("status")), qPrintable(problem));
    }
    QVERIFY(!parsePluginManifest(R"({"schema": 1, "name": "N", "status": {"id": "s"}})",
                                 QStringLiteral("/plugins/n"), &problem));

    // Its answer.
    auto answer = parsePluginStatus(R"({"text": "  New  releases ", "count": 3,
                                        "detail": "3 new releases by your artists"})",
                                    &problem);
    QVERIFY2(answer.has_value(), qPrintable(problem));
    QCOMPARE(answer->text, QStringLiteral("New releases"));
    QCOMPARE(answer->count, 3);
    QCOMPARE(answer->detail, QStringLiteral("3 new releases by your artists"));
    QVERIFY(answer->shown());
    // Nothing to say: not shown.
    answer = parsePluginStatus(R"({})", &problem);
    QVERIFY2(answer.has_value(), qPrintable(problem));
    QVERIFY(!answer->shown());
    answer = parsePluginStatus(R"({"text": "", "count": 0})", &problem);
    QVERIFY(answer.has_value() && !answer->shown());
    // A count alone is shown.
    answer = parsePluginStatus(R"({"count": 2})", &problem);
    QVERIFY(answer.has_value() && answer->shown());
    for (const auto* wrong : {
             "not json",
             R"([1])",
             R"({"text": "x", "icon": "star"})",
             R"({"text": 5})",
             R"({"count": -1})",
             R"({"count": 1.5})",
             R"({"count": "3"})",
             R"({"text": "far too many words for a status bar, which holds a few"})",
         }) {
        QVERIFY2(!parsePluginStatus(wrong, &problem).has_value(), wrong);
    }

    // What its run is told.
    const auto input =
        QJsonDocument::fromJson(
            pluginStatusInput(news,
                              PluginEngine{.name = QStringLiteral("gemenon"),
                                           .address = QStringLiteral("nas:6603"),
                                           .here = false},
                              QJsonObject{{QStringLiteral("url"), QStringLiteral("http://dw")}}))
            .object();
    QCOMPARE(input.value(QStringLiteral("schema")).toInt(), 1);
    QCOMPARE(input.value(QStringLiteral("status")).toString(), QStringLiteral("new"));
    QCOMPARE(input.value(QStringLiteral("engine")).toObject().value(QStringLiteral("name")),
             QJsonValue{QStringLiteral("gemenon")});
    QCOMPARE(input.value(QStringLiteral("settings")).toObject().value(QStringLiteral("url")),
             QJsonValue{QStringLiteral("http://dw")});
    QSettings{}.remove(QStringLiteral("plugins"));
}

// A plugin's icon, and a panel's own, an SVG within its folder; a
// track's row, how far it has come.
void PluginsTest::iconsAndProgressAreRead() {
    QString problem;
    const auto read = [&problem](const QString& plugin_icon, const QString& panel_icon) {
        problem.clear();
        return parsePluginManifest(
            QStringLiteral(R"({"schema": 1, "name": "News"%1, "panels": [
                              {"id": "releases", "label": "New releases", "run": ["./n"]%2},
                              {"id": "missing", "label": "Missing", "run": ["./n"]}]})")
                .arg(plugin_icon.isEmpty() ? QString{}
                                           : QStringLiteral(R"(, "icon": "%1")").arg(plugin_icon),
                     panel_icon.isEmpty() ? QString{}
                                          : QStringLiteral(R"(, "icon": "%1")").arg(panel_icon))
                .toUtf8(),
            QStringLiteral("/plugins/news"), &problem);
    };
    const auto both = read(QStringLiteral("icon.svg"), QStringLiteral("art/bell.svg"));
    QVERIFY2(both.has_value(), qPrintable(problem));
    QCOMPARE(both->icon, QStringLiteral("/plugins/news/icon.svg"));
    QCOMPARE(both->panels.front().icon, QStringLiteral("/plugins/news/art/bell.svg"));
    // A panel naming none has its plugin's.
    QCOMPARE(both->panels.back().icon, QStringLiteral("/plugins/news/icon.svg"));
    const auto none = read({}, {});
    QVERIFY2(none.has_value(), qPrintable(problem));
    QVERIFY(none->icon.isEmpty() && none->panels.front().icon.isEmpty());
    // Within its folder, an SVG -- nothing else.
    for (const auto& wrong : {QStringLiteral("/usr/share/icons/x.svg"),
                              QStringLiteral("../other/icon.svg"), QStringLiteral("icon.png")}) {
        QVERIFY(!read(wrong, {}));
        QVERIFY(problem.contains(QStringLiteral("icon")));
        QVERIFY(!read({}, wrong));
        QVERIFY(problem.contains(QStringLiteral("panel \"releases\"")));
    }

    const auto row = [](const QString& progress) {
        return parsePluginPanel(
            QStringLiteral(R"({"title": "", "parts": [{"track": "Record", "progress": %1}]})")
                .arg(progress)
                .toUtf8(),
            nullptr);
    };
    const auto coming = row(QStringLiteral("40"));
    QVERIFY(coming.has_value());
    QCOMPARE(std::get<PluginPanelContent::Track>(coming->parts.front()).progress,
             std::optional<int>{40});
    QVERIFY(row(QStringLiteral("0")).has_value());
    QVERIFY(row(QStringLiteral("100")).has_value());
    for (const auto& wrong : {QStringLiteral("101"), QStringLiteral("-1"), QStringLiteral("4.5"),
                              QStringLiteral("\"40\"")}) {
        QString why;
        QVERIFY(!parsePluginPanel(
            QStringLiteral(R"({"title": "", "parts": [{"track": "R", "progress": %1}]})")
                .arg(wrong)
                .toUtf8(),
            &why));
        QVERIFY2(why.contains(QStringLiteral("progress")), qPrintable(why));
    }
    const auto plain = parsePluginPanel(R"({"title": "", "parts": [{"track": "R"}]})", nullptr);
    QVERIFY(plain.has_value() &&
            !std::get<PluginPanelContent::Track>(plain->parts.front()).progress.has_value());
}

// melody://choose/release: a panel's tracks -- a CD's -- read from the
// link, and the release chosen told back to it with its medium.
void PluginsTest::aReleaseIsChosenForAPanel() {
    QString why;
    const auto asked = parsePluginReleaseChoice(
        QUrl{QStringLiteral("melody://choose/release?panel=audiodump/rip&action=release"
                            "&artist=Girls%20Aloud&album=Out%20of%20Control"
                            "&length=245000&length=212400&title=The%20Promise&title=")},
        &why);
    QVERIFY2(asked.has_value(), qPrintable(why));
    QCOMPARE(asked->plugin, QStringLiteral("audiodump"));
    QCOMPARE(asked->panel, QStringLiteral("rip"));
    QCOMPARE(asked->action, QStringLiteral("release"));
    QCOMPARE(asked->artist, QStringLiteral("Girls Aloud"));
    QCOMPARE(asked->album, QStringLiteral("Out of Control"));
    QVERIFY(asked->release.isEmpty());
    QCOMPARE(asked->lengths_ms, (std::vector<std::int64_t>{245'000, 212'400}));
    QCOMPARE(asked->titles, (QStringList{QStringLiteral("The Promise"), QString{}}));

    // What cannot be answered, or has no tracks, is refused and said why.
    for (const auto* wrong :
         {"melody://choose/release?action=release&length=1000",
          "melody://choose/release?panel=audiodump&action=release&length=1000",
          "melody://choose/release?panel=audiodump/rip&length=1000",
          "melody://choose/release?panel=audiodump/rip&action=release",
          "melody://choose/release?panel=audiodump/rip&action=release&length=soon",
          "melody://choose/release?panel=audiodump/rip&action=release&length=1000&title=a&title=b",
          "melody://choose/artist?panel=audiodump/rip&action=release&length=1000"}) {
        why.clear();
        QVERIFY2(!parsePluginReleaseChoice(QUrl{QString::fromLatin1(wrong)}, &why), wrong);
        QVERIFY2(!why.isEmpty(), wrong);
    }

    // Chosen: the panel is asked with the release and the disc of it.
    PluginPanel panel;
    panel.id = QStringLiteral("rip");
    const auto input = QJsonDocument::fromJson(pluginPanelInput(
        panel, PluginEngine{}, std::nullopt, std::nullopt, {}, {}, {},
        PluginPanelAction{.id = QStringLiteral("release"),
                          .value = QStringLiteral("e672ffc3-91d4-4cd3-8bd6-b032b96701d8"),
                          .inputs = {},
                          .more = QJsonObject{{QStringLiteral("medium"), 2}}}));
    const auto action = input.object().value(QStringLiteral("action")).toObject();
    QCOMPARE(action.value(QStringLiteral("id")).toString(), QStringLiteral("release"));
    QCOMPARE(action.value(QStringLiteral("value")).toString(),
             QStringLiteral("e672ffc3-91d4-4cd3-8bd6-b032b96701d8"));
    QCOMPARE(action.value(QStringLiteral("medium")).toInt(), 2);
}

void PluginsTest::libraryLinksAndAlbumCoversAreRead() {
    QString why;
    const auto show = parsePluginLibraryLink(
        QUrl{QStringLiteral("melody://library/show?artist=Testament&album=Low"
                            "&title=Hail%20Mary&mbid=05106775-5d45-4131-aecc-1177f813ba11"
                            "&fallback=https://example.org/track/90")},
        &why);
    QVERIFY2(show.has_value(), qPrintable(why));
    QCOMPARE(show->action, PluginLibraryLink::Action::show);
    QCOMPARE(show->artist, QStringLiteral("Testament"));
    QCOMPARE(show->album, QStringLiteral("Low"));
    QCOMPARE(show->title, QStringLiteral("Hail Mary"));
    QCOMPARE(show->artist_mbid, QStringLiteral("05106775-5d45-4131-aecc-1177f813ba11"));
    QCOMPARE(show->fallback, QStringLiteral("https://example.org/track/90"));

    const auto track_queries = pluginLibraryQueries(*show);
    QCOMPARE(track_queries.size(), 2);
    for (const auto& candidate : track_queries) {
        const auto compiled = query::compile_tkq(candidate.toStdString());
        QVERIFY2(compiled.has_value(), qPrintable(candidate));
    }
    QVERIFY(track_queries.first().contains(QStringLiteral("album IS \"Low\"")));
    QVERIFY(track_queries.first().contains(QStringLiteral("title IS \"Hail Mary\"")));

    const auto album = parsePluginLibraryLink(
        QUrl{QStringLiteral(
            "melody://library/play?artist=88%20Fingers%20Louie&album=Behind%20Bars")},
        &why);
    QVERIFY2(album.has_value(), qPrintable(why));
    QCOMPARE(album->action, PluginLibraryLink::Action::play);
    const auto album_queries = pluginLibraryQueries(*album);
    QCOMPARE(album_queries.size(), 2);
    QVERIFY(album_queries.at(0).contains(QStringLiteral("album IS \"Behind Bars\"")));
    QVERIFY(album_queries.at(1).contains(QStringLiteral("album HAS \"Behind Bars\"")));
    for (const auto& candidate : album_queries) {
        const auto compiled = query::compile_tkq(candidate.toStdString());
        QVERIFY2(compiled.has_value(), qPrintable(candidate));
    }

    const auto queued = parsePluginLibraryLink(
        QUrl{QStringLiteral("melody://library/queue?artist=Testament")}, &why);
    QVERIFY2(queued.has_value(), qPrintable(why));
    QCOMPARE(queued->action, PluginLibraryLink::Action::queue);

    for (const auto* wrong : {"melody://library/delete?artist=Testament", "melody://library/show",
                              "melody://library/show?artist=Testament&fallback=file:///etc/passwd",
                              "melody://other/show?artist=Testament"}) {
        why.clear();
        QVERIFY2(!parsePluginLibraryLink(QUrl{QString::fromLatin1(wrong)}, &why), wrong);
        QVERIFY2(!why.isEmpty(), wrong);
    }

    // Panel track rows accept melody://album-cover? fallback sources and melody://library/ links.
    QString problem;
    const auto parsed = parsePluginPanel(
        R"({"title": "", "parts": [{"track": "Low", "artist": "Testament",
             "cover": ["melody://album-cover?artist=Testament&album=Low", "https://example.org/c.jpg"],
             "url": "melody://library/show?artist=Testament&album=Low&fallback=https://example.org/album/50",
             "buttons": [{"text": "Play", "url": "melody://library/play?artist=Testament&album=Low", "role": "quiet"}]}]})",
        &problem);
    QVERIFY2(parsed.has_value(), qPrintable(problem));
}

// Every official plugin reads, and the icons it names are there.
void PluginsTest::officialPluginsReadWithTheirIcons() {
    const QDir official{QStringLiteral(MELODY_SOURCE_DIR "/plugins")};
    const auto names = official.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    QVERIFY(names.contains(QStringLiteral("dropwatch")) && names.contains(QStringLiteral("karma")));
    for (const auto& name : names) {
        const auto folder = official.filePath(name);
        QFile file{folder + QStringLiteral("/plugin.json")};
        if (!file.exists()) {
            continue;
        }
        QVERIFY(file.open(QIODevice::ReadOnly));
        QString problem;
        const auto plugin = parsePluginManifest(file.readAll(), folder, &problem);
        QVERIFY2(plugin.has_value(), qPrintable(name + QStringLiteral(": ") + problem));
        QVERIFY2(QFile::exists(plugin->icon), qPrintable(name));
        for (const auto& panel : plugin->panels) {
            QVERIFY2(QFile::exists(panel.icon), qPrintable(name + QLatin1Char('/') + panel.id));
        }
    }
}

// A provider of the artist's albums, and a panel told them --
// About, from dropwatch.
void PluginsTest::aDiscographyIsProvidedToAPanel() {
    QString problem;
    const auto plugin = parsePluginManifest(
        R"({"schema": 1, "name": "Albums", "providers": [{"id": "albums",
            "provides": "discography", "run": ["./albums"]}],
            "panels": [{"id": "about", "label": "About", "run": ["./about"],
                        "provided": ["discography"]},
                       {"id": "plain", "label": "Plain", "run": ["./plain"]}]})",
        QStringLiteral("/plugins/albums"), &problem);
    QVERIFY2(plugin.has_value(), qPrintable(problem));
    QCOMPARE(plugin->providers.front().provides, QStringLiteral("discography"));
    QVERIFY(plugin->panels.front().discography);
    QVERIFY(!plugin->panels.back().discography);
    // A side panel unless it says it is a window of its own.
    QVERIFY(!plugin->panels.front().window);
    const auto windowed = parsePluginManifest(
        R"({"schema": 1, "name": "W", "panels": [{"id": "p", "label": "P", "run": ["x"],
            "window": true}]})",
        QStringLiteral("/p"), &problem);
    QVERIFY2(windowed && windowed->panels.front().window, qPrintable(problem));
    QVERIFY(!parsePluginManifest(R"({"schema": 1, "name": "W", "panels": [{"id": "p",
                                   "label": "P", "run": ["x"], "window": "yes"}]})",
                                 QStringLiteral("/p"), &problem));
    QVERIFY(problem.contains(QStringLiteral("window")));
    for (const auto* broken :
         {R"({"schema": 1, "name": "W", "panels": [{"id": "p", "label": "P", "run": ["x"],
             "provided": ["lyrics"]}]})",
          R"({"schema": 1, "name": "W", "panels": [{"id": "p", "label": "P", "run": ["x"],
             "provided": "discography"}]})"}) {
        problem.clear();
        QVERIFY2(!parsePluginManifest(broken, QStringLiteral("/p"), &problem), broken);
        QVERIFY(problem.contains(QStringLiteral("provided")));
    }

    // Its answer: the albums and whose list they are; {} for an artist it
    // does not know.
    const auto found = parsePluginDiscography(
        R"({"source": "dropwatch", "albums": [{"title": "The Legacy", "id": "rg-1",
            "date": "1987-04-21", "kind": "Album",
            "url": "https://musicbrainz.org/release-group/rg-1"},
            {"title": "First Strike", "kind": "EP", "master": "42"}]})",
        &problem);
    QVERIFY2(found && *found, qPrintable(problem));
    QCOMPARE((*found)->value(QStringLiteral("source")).toString(), QStringLiteral("dropwatch"));
    QCOMPARE((*found)->value(QStringLiteral("albums")).toArray().size(), 2);
    const auto unknown = parsePluginDiscography("{}", &problem);
    QVERIFY(unknown && !*unknown);
    for (const auto* broken :
         {R"({"albums": []})", R"({"source": "d"})", R"({"source": "d", "albums": [{}]})",
          R"({"source": "d", "albums": [{"title": "T", "year": "1987"}]})",
          R"({"source": "d", "albums": [{"title": "T", "date": 1987}]})",
          R"({"source": "d", "albums": [{"title": "T", "url": "file:///etc/passwd"}]})",
          R"({"source": "d", "albums": [], "more": 1})", "x"}) {
        problem.clear();
        QVERIFY2(!parsePluginDiscography(broken, &problem), broken);
        QVERIFY(!problem.isEmpty());
    }

    // The provider is told what plays, with its tags -- the artist's
    // MusicBrainz id among them.
    const PluginTrack playing{.path = "/srv/music/Testament/01.flac",
                              .title = "Over the Wall",
                              .artist = "Testament",
                              .album = "The Legacy",
                              .album_artist = "Testament",
                              .date = "1987",
                              .track_number = "1"};
    const auto asked =
        QJsonDocument::fromJson(
            pluginProviderInput(plugin->providers.front(), PluginEngine{}, playing, std::nullopt,
                                {"/srv/music"}, {},
                                PluginTags{{"musicbrainzalbumartistid", {"artist-id"}}}))
            .object();
    QCOMPARE(asked.value(QStringLiteral("provide")).toString(), QStringLiteral("discography"));
    QCOMPARE(asked.value(QStringLiteral("playing"))
                 .toObject()
                 .value(QStringLiteral("tags"))
                 .toObject()
                 .value(QStringLiteral("musicbrainzalbumartistid"))
                 .toArray()
                 .first()
                 .toString(),
             QStringLiteral("artist-id"));

    // A panel asking is told the answer; one not asking, nothing.
    PluginPanelLibrary library;
    library.discography = **found;
    const auto told = [&](const PluginPanel& panel) {
        return QJsonDocument::fromJson(pluginPanelInput(panel, PluginEngine{}, playing,
                                                        std::nullopt, {"/srv/music"}, {}, library))
            .object();
    };
    QCOMPARE(told(plugin->panels.front()).value(QStringLiteral("discography")).toObject(), **found);
    QVERIFY(!told(plugin->panels.back()).contains(QStringLiteral("discography")));
    library.discography.reset();
    QVERIFY(!told(plugin->panels.front()).contains(QStringLiteral("discography")));
}

// A button opening another plugin's panel shows while that
// panel is there; any other button, always.
void PluginsTest::buttonsToPanelsNotThereAreLeftOut() {
    QString problem;
    auto content = parsePluginPanel(R"json({"title": "", "parts": [
        {"track": "Collapsing Empires", "url": "melody://panel/gone/info", "buttons": [
            {"text": "Find", "url": "melody://panel/karma/search?action=search&value=x"},
            {"text": "Elsewhere", "url": "melody://panel/gone/search"},
            {"text": "Read", "action": "read", "value": "1", "role": "quiet"},
            {"text": "Page", "url": "https://musicbrainz.org/"},
            {"text": "Add", "url": "melody://list/add?name=D&path=/x"},
            {"text": "Odd", "url": "melody://panel/karma"}]},
        {"link": "Missing link", "url": "melody://panel/gone/search"},
        {"link": "Kept link", "url": "melody://panel/karma/search"},
        {"text": "Item with missing panel", "url": "melody://panel/gone/search"},
        {"status": "1 unread", "buttons": [
            {"text": "Open", "url": "melody://panel/gone/p"}]}]})json",
                                    &problem);
    QVERIFY2(content.has_value(), qPrintable(problem));
    QStringList asked;
    leaveOutPanelsNotThere(*content, [&asked](const QString& plugin, const QString& panel) {
        asked << plugin + QLatin1Char('/') + panel;
        return plugin == QStringLiteral("karma") && panel == QStringLiteral("search");
    });
    QCOMPARE(content->parts.size(), std::size_t{4U});
    const auto& track = std::get<PluginPanelContent::Track>(content->parts[0]);
    QStringList kept;
    for (const auto& button : track.buttons) {
        kept << button.text;
    }
    QCOMPARE(kept, (QStringList{QStringLiteral("Find"), QStringLiteral("Read"),
                                QStringLiteral("Page"), QStringLiteral("Add")}));
    QVERIFY(track.url.isEmpty());
    QCOMPARE(std::get<PluginPanelContent::Link>(content->parts[1]).text,
             QStringLiteral("Kept link"));
    QVERIFY(std::get<PluginPanelContent::Item>(content->parts[2]).url.isEmpty());
    QVERIFY(std::get<PluginPanelContent::Status>(content->parts[3]).buttons.empty());
    QVERIFY(asked.contains(QStringLiteral("karma/search")));
    QVERIFY(asked.contains(QStringLiteral("gone/search")));
    QVERIFY(asked.contains(QStringLiteral("gone/p")));
}

// A trigger runs on the library's news, every so often, at start
// or by hand -- read with every key checked, and told what started it.
void PluginsTest::triggersAreReadAndTold() {
    QString problem;
    const auto read = [&problem](const QString& triggers, const QString& settings = {}) {
        problem.clear();
        return parsePluginManifest(
            QStringLiteral(R"({"schema": 1, "name": "Page", "triggers": [%1]%2})")
                .arg(triggers, settings.isEmpty()
                                   ? QString{}
                                   : QStringLiteral(R"(, "settings": [%1])").arg(settings))
                .toUtf8(),
            QStringLiteral("/plugins/page"), &problem);
    };
    const auto plugin = read(QStringLiteral(R"({"id": "page", "label": "Write the page",
                                "on": ["library-changed", "hand", "every"], "every": 90,
                                "run": ["./page"], "result": "notify", "timeout": 3600},
                               {"id": "new", "on": "albums-added", "run": ["./new"]})"));
    QVERIFY2(plugin.has_value(), qPrintable(problem));
    QCOMPARE(plugin->triggers.size(), std::size_t{2U});
    const auto& page = plugin->triggers.front();
    QCOMPARE(page.label, QStringLiteral("Write the page"));
    QCOMPARE(page.on.size(), std::size_t{3U});
    QVERIFY(page.notify);
    QCOMPARE(page.timeout_seconds, 3600);
    QCOMPARE(pluginTriggerMinutes(*plugin, page), 90);
    const auto& added = plugin->triggers.back();
    QCOMPARE(added.on, std::vector{PluginTrigger::When::albums_added});
    QVERIFY(!added.notify);
    QCOMPARE(added.timeout_seconds, 600);
    QCOMPARE(pluginTriggerMinutes(*plugin, added), 0);

    // Its interval a setting's: read when it is built; not a number, none.
    const auto every =
        read(QStringLiteral(R"({"id": "tick", "on": "every", "every": "minutes", "run": ["./t"]})"),
             QStringLiteral(R"({"key": "minutes", "label": "Minutes", "default": "15"})"));
    QVERIFY2(every.has_value(), qPrintable(problem));
    QCOMPARE(pluginTriggerMinutes(*every, every->triggers.front()), 15);
    QSettings{}.setValue(pluginSettingKey(QStringLiteral("page"), QStringLiteral("minutes")),
                         QStringLiteral("soon"));
    QCOMPARE(pluginTriggerMinutes(*every, every->triggers.front()), 0);
    QSettings{}.remove(QStringLiteral("plugins"));

    const auto refused = [&read, &problem](const QString& triggers) {
        return !read(triggers).has_value() && !problem.isEmpty();
    };
    const auto schedule =
        QStringLiteral(R"({"id":"weekly","on":"every","every":%1,"run":["./x"],"timeout":%2})");
    const auto weekly = read(schedule.arg(10080).arg(21600));
    QVERIFY2(weekly.has_value(), qPrintable(problem));
    QCOMPARE(weekly->triggers.front().timeout_seconds, 21600);
    QCOMPARE(pluginTriggerMinutes(*weekly, weekly->triggers.front()), 10080);
    QVERIFY(refused(schedule.arg(10081).arg(21600)));
    QVERIFY(refused(schedule.arg(10080).arg(21601)));
    QVERIFY(refused(QStringLiteral(R"({"id":"x","on":"start","run":["./x",12]})")));
    QVERIFY(refused(QStringLiteral(R"({"on": "start", "run": ["./x"]})")));
    QVERIFY(refused(QStringLiteral(R"({"id": "x", "on": "sometimes", "run": ["./x"]})")));
    QVERIFY(refused(QStringLiteral(R"({"id": "x", "on": [], "run": ["./x"]})")));
    QVERIFY(refused(QStringLiteral(R"({"id": "x", "on": "hand", "run": ["./x"]})")));
    QVERIFY(refused(QStringLiteral(R"({"id": "x", "on": "every", "run": ["./x"]})")));
    QVERIFY(refused(QStringLiteral(R"({"id": "x", "on": "start", "every": 5, "run": ["./x"]})")));
    QVERIFY(refused(QStringLiteral(R"({"id": "x", "on": "every", "every": 0, "run": ["./x"]})")));
    QVERIFY(refused(
        QStringLiteral(R"({"id": "x", "on": "every", "every": "nothing", "run": ["./x"]})")));
    QVERIFY(refused(QStringLiteral(R"({"id": "x", "on": "start"})")));
    // A trigger may copy what it prints; a list is an action's.
    QVERIFY(
        refused(QStringLiteral(R"({"id": "x", "on": "start", "run": ["./x"], "result": "list"})")));
    QVERIFY(refused(QStringLiteral(R"({"id": "x", "on": "start", "run": ["./x"], "timeout": 0})")));
    QVERIFY(refused(QStringLiteral(R"({"id": "x", "on": "start", "run": ["./x"], "x": 1})")));
    QVERIFY(refused(QStringLiteral(R"({"id": "x", "on": "start", "run": ["./x"]},
                                      {"id": "x", "on": "hand", "label": "X", "run": ["./x"]})")));

    // Told what started it; albums only when albums came.
    const auto albums = pluginAlbums({PluginTrack{.path = "/srv/music/A/B/01.flac",
                                                  .title = {},
                                                  .artist = "A",
                                                  .album = "B",
                                                  .album_artist = "A",
                                                  .date = "1999",
                                                  .track_number = {}}},
                                     {"/srv/music"});
    const auto told = QJsonDocument::fromJson(
                          pluginTriggerInput(added, PluginTrigger::When::albums_added,
                                             PluginEngine{.name = QStringLiteral("nas"),
                                                          .address = QStringLiteral("nas:6601"),
                                                          .here = false},
                                             albums, {"/srv/music"}, {}))
                          .object();
    QCOMPARE(told.value(QStringLiteral("trigger")).toString(), QStringLiteral("new"));
    QCOMPARE(told.value(QStringLiteral("on")).toString(), QStringLiteral("albums-added"));
    QCOMPARE(told.value(QStringLiteral("engine")).toObject().value(QStringLiteral("address")),
             QJsonValue{QStringLiteral("nas:6601")});
    QCOMPARE(told.value(QStringLiteral("music_folders")).toArray().first().toString(),
             QStringLiteral("/srv/music"));
    const auto album = told.value(QStringLiteral("albums")).toArray().first().toObject();
    QCOMPARE(album.value(QStringLiteral("folder")).toString(), QStringLiteral("/srv/music/A/B"));
    QCOMPARE(album.value(QStringLiteral("relative_folder")).toString(), QStringLiteral("A/B"));
    const auto by_hand = QJsonDocument::fromJson(pluginTriggerInput(page, PluginTrigger::When::hand,
                                                                    PluginEngine{}, {}, {}, {}))
                             .object();
    QCOMPARE(by_hand.value(QStringLiteral("on")).toString(), QStringLiteral("hand"));
    QVERIFY(!by_hand.contains(QStringLiteral("albums")));
}

// The official Listen together plugin is one panel --
// a room's name and password to start or join one; in a room, the party,
// the queue with a vote for each suggestion, what played, who listens --
// asking the engine through melody-cli, here a stand-in that writes down
// what it was asked.
void PluginsTest::theTogetherPluginAsksTheEngine() {
    const QString folder = QStringLiteral(MELODY_SOURCE_DIR "/plugins/together");
    QFile manifest_file{folder + QStringLiteral("/plugin.json")};
    QVERIFY(manifest_file.open(QIODevice::ReadOnly));
    QString problem;
    const auto together = parsePluginManifest(manifest_file.readAll(), folder, &problem);
    QVERIFY2(together.has_value(), qPrintable(problem));
    // Nothing in menus but suggesting; the panel is the rest.
    QCOMPARE(together->actions.size(), std::size_t{1U});
    QCOMPARE(together->panels.size(), std::size_t{1U});
    const auto& room_panel = together->panels.front();

    QTemporaryDir bin;
    QVERIFY(bin.isValid());
    const auto asked = bin.filePath(QStringLiteral("asked"));
    const auto in_room = bin.filePath(QStringLiteral("in-room"));
    writeFile(bin.filePath(QStringLiteral("melody-cli")),
              QStringLiteral(R"sh(#!/bin/sh
echo "$*|$MELODY_SERVER|$MELODY_TOGETHER_PASSWORD" >> '%1'
case "$3" in
  host|join) touch '%2'; echo '{"invite":"https://t.example/rooms/friday-doom#letmein"}' ;;
  leave) rm -f '%2' ;;
  status)
    if [ -e '%2' ]; then
      echo '{"role":"host","room":"friday-doom","invite":"https://t.example/rooms/friday-doom#letmein","listeners":["Ana"],"track":"Royal Thunder — Time Machine","message":"","party":true,"suggestions":[{"id":7,"name":"Ana","title":"Glow","artist":"Royal Thunder","votes":2,"voted":true,"ready":true}],"by":"Ana","next":"Royal Thunder — Forget You","history":["Royal Thunder — Wake Up"],"upcoming":[]}'
    else
      echo '{"role":"","message":""}'
    fi ;;
  suggest) echo '{"id":8}' ;;
esac
)sh")
                  .arg(asked, in_room)
                  .toUtf8(),
              true);
    const auto path = qgetenv("PATH");
    qputenv("PATH", QFile::encodeName(bin.path()) + ":" + path);
    const PluginEngine nas{.name = QStringLiteral("gemenon"),
                           .address = QStringLiteral("gemenon:6603"),
                           .here = false};
    const QJsonObject settings{{QStringLiteral("server"), QStringLiteral("https://t.example")},
                               {QStringLiteral("name"), QStringLiteral("Bo")},
                               {QStringLiteral("server_password"), QString{}}};
    const auto show = [&](const std::optional<PluginPanelAction>& action) {
        const auto shown = run(*together, room_panel,
                               pluginPanelInput(room_panel, nas, std::nullopt, std::nullopt, {},
                                                settings, {}, action));
        QString why;
        auto drawn = parsePluginPanel(shown.text.toUtf8(), &why);
        if (!shown.succeeded || !drawn) {
            qWarning() << shown.text << why;
        }
        return drawn.value_or(PluginPanelContent{});
    };
    const auto has = [](const PluginPanelContent& drawn, const auto& match) {
        return std::ranges::any_of(drawn.parts, match);
    };

    // Out of a room: its name and password, the password a secret.
    auto drawn = show(std::nullopt);
    QVERIFY(has(drawn, [](const auto& part) {
        const auto* input = std::get_if<PluginPanelContent::Input>(&part);
        return input != nullptr && input->key == QStringLiteral("password") && input->secret;
    }));
    // Join, its password missing: said, nothing asked.
    drawn = show(PluginPanelAction{
        .id = QStringLiteral("join"),
        .value = {},
        .inputs = QJsonObject{{QStringLiteral("room"), QStringLiteral("friday-doom")}},
        .more = {}});
    QVERIFY(has(drawn, [](const auto& part) {
        const auto* para = std::get_if<PluginPanelContent::Paragraph>(&part);
        return para != nullptr && para->text.contains(QStringLiteral("password"));
    }));

    // Started, as typed: the room's name and password, the name set.
    static_cast<void>(show(PluginPanelAction{
        .id = QStringLiteral("start"),
        .value = {},
        .inputs = QJsonObject{{QStringLiteral("room"), QStringLiteral("Friday-Doom")},
                              {QStringLiteral("password"), QStringLiteral("letmein")}},
        .more = {}}));
    QFile lines{asked};
    QVERIFY(lines.open(QIODevice::ReadOnly));
    QVERIFY(QString::fromUtf8(lines.readAll())
                .contains(QStringLiteral("--json together host https://t.example friday-doom "
                                         "letmein Bo|gemenon:6603|")));
    // A vote, pressed.
    static_cast<void>(show(PluginPanelAction{
        .id = QStringLiteral("vote"), .value = QStringLiteral("7"), .inputs = {}, .more = {}}));
    QFile again{asked};
    QVERIFY(again.open(QIODevice::ReadOnly));
    QVERIFY(QString::fromUtf8(again.readAll())
                .contains(QStringLiteral("--json together vote 7|gemenon:6603|")));

    // Suggesting, from the tracks chosen: their paths, as the engine has them.
    const auto suggest = together->actions.front();
    const auto albums = pluginAlbums({PluginTrack{.path = "/srv/music/A/B/01.flac",
                                                  .title = {},
                                                  .artist = "A",
                                                  .album = "B",
                                                  .album_artist = "A",
                                                  .date = {},
                                                  .track_number = {}}},
                                     {"/srv/music"});
    const auto suggested =
        run(*together, suggest, pluginInput(suggest, nas, albums, {"/srv/music"}, settings));
    QVERIFY2(suggested.succeeded, qPrintable(suggested.text));
    QFile third{asked};
    QVERIFY(third.open(QIODevice::ReadOnly));
    QVERIFY(QString::fromUtf8(third.readAll())
                .contains(QStringLiteral(
                    "--json together suggest /srv/music/A/B/01.flac|gemenon:6603|")));
    qputenv("PATH", path);
}

// The official Scripts plugin: the command set for a trigger, run with sh,
// told what started it; for new albums once each, {} its folder.
void PluginsTest::theScriptsPluginRunsTheCommandsSet() {
    const QString folder = QStringLiteral(MELODY_SOURCE_DIR "/plugins/scripts");
    QFile manifest_file{folder + QStringLiteral("/plugin.json")};
    QVERIFY(manifest_file.open(QIODevice::ReadOnly));
    QString problem;
    const auto scripts = parsePluginManifest(manifest_file.readAll(), folder, &problem);
    QVERIFY2(scripts.has_value(), qPrintable(problem));
    QCOMPARE(scripts->triggers.size(), std::size_t{5U});
    const auto trigger = [&scripts](const QString& id) {
        return *std::ranges::find(scripts->triggers, id, &PluginTrigger::id);
    };
    QCOMPARE(pluginTriggerMinutes(*scripts, trigger(QStringLiteral("every"))), 60);

    QTemporaryDir out;
    QVERIFY(out.isValid());
    const auto said = out.filePath(QStringLiteral("said"));
    const auto set = [&scripts](const QString& key, const QString& value) {
        QSettings{}.setValue(pluginSettingKey(scripts->name, key), value);
    };
    set(QStringLiteral("albums"),
        QStringLiteral(R"(printf '%s|%s|%s\n' {} "$MELODY_ALBUM_TITLE" "$MELODY_TRIGGER" >> ')") +
            said + QStringLiteral("'"));
    set(QStringLiteral("library"), QStringLiteral("echo written; false"));
    const auto albums = pluginAlbums({PluginTrack{.path = "/srv/music/A/It's/01.flac",
                                                  .title = {},
                                                  .artist = "A",
                                                  .album = "It's",
                                                  .album_artist = "A",
                                                  .date = "1999",
                                                  .track_number = {}},
                                      PluginTrack{.path = "/srv/music/C/D/01.flac",
                                                  .title = {},
                                                  .artist = "C",
                                                  .album = "D",
                                                  .album_artist = "C",
                                                  .date = "2001",
                                                  .track_number = {}}},
                                     {"/srv/music"});
    const auto added =
        run(*scripts, trigger(QStringLiteral("albums")),
            pluginTriggerInput(trigger(QStringLiteral("albums")), PluginTrigger::When::albums_added,
                               PluginEngine{}, albums, {"/srv/music"}, pluginSettings(*scripts)));
    QVERIFY2(added.succeeded, qPrintable(added.text));
    QFile lines{said};
    QVERIFY(lines.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(lines.readAll()),
             QStringLiteral("/srv/music/A/It's|It's|albums-added\n"
                            "/srv/music/C/D|D|albums-added\n"));

    // A command that fails says so, with what it printed.
    const auto changed = run(*scripts, trigger(QStringLiteral("library")),
                             pluginTriggerInput(trigger(QStringLiteral("library")),
                                                PluginTrigger::When::library_changed,
                                                PluginEngine{}, {}, {}, pluginSettings(*scripts)));
    QVERIFY(!changed.succeeded);
    // None set: nothing runs -- but asked by hand, it says what to set.
    const auto started =
        run(*scripts, trigger(QStringLiteral("start")),
            pluginTriggerInput(trigger(QStringLiteral("start")), PluginTrigger::When::start,
                               PluginEngine{}, {}, {}, pluginSettings(*scripts)));
    QVERIFY2(started.succeeded, qPrintable(started.text));
    const auto by_hand =
        run(*scripts, trigger(QStringLiteral("hand")),
            pluginTriggerInput(trigger(QStringLiteral("hand")), PluginTrigger::When::hand,
                               PluginEngine{}, {}, {}, pluginSettings(*scripts)));
    QVERIFY(!by_hand.succeeded);
    QVERIFY2(by_hand.text.contains(QStringLiteral("No command is set")), qPrintable(by_hand.text));
    QSettings{}.remove(QStringLiteral("plugins"));
}

} // namespace trackknife::bench

QTEST_GUILESS_MAIN(trackknife::bench::PluginsTest)

#include "plugins_test.moc"
