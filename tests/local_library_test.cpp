// SPDX-License-Identifier: GPL-3.0-only

#include "bench/bench_main_window.hpp"
#include "bench/bench_main_window_helpers.hpp"
#include "bench/catalogue_source.hpp"
#include "bench/dynamic_playlist_dialog.hpp"
#include "bench/dynamic_playlist_service.hpp"
#include "bench/local_library_panel.hpp"
#include "bench/search_dialog.hpp"
#include "test_engine.hpp"
#include "trackknife/core/local_sources.hpp"
#include "trackknife/core/sha256.hpp"
#include "trackknife/engine/dynamic_rules.hpp"
#include "trackknife/engine/local_catalogue.hpp"
#include "trackknife/engine/workspace.hpp"
#include "trackknife/formats/artwork.hpp"
#include "trackknife/metadata/local_reader.hpp"
#include "trackknife/persistence/list_repository.hpp"
#include "trackknife/persistence/local_library.hpp"
#include "trackknife/persistence/rating_identity.hpp"
#include "uicommon/library_tree_view.hpp"
#include "uicommon/local_artwork.hpp"
#include "uicommon/local_files_mime_data.hpp"
#include "uicommon/queue_table_view.hpp"
#include "workspace/library_buttons.hpp"
#include "workspace/preset_service.hpp"

#include <QAction>
#include <QBuffer>
#include <QCheckBox>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QSettings>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QTreeView>
#include <QtTest>

#include <sqlite3.h>
#include <taglib/flacfile.h>
#include <taglib/flacpicture.h>
#include <taglib/tpropertymap.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <thread>

namespace trackknife::bench {
namespace {

std::string fixture(const std::filesystem::path& root, const std::string& name,
                    const std::string& title = "First song",
                    const std::string& album = "Test album",
                    const std::string& track_number = "3") {
    std::filesystem::create_directories(root);
    QFile encoded{QStringLiteral(MELODY_AUDIO_FIXTURE_DIR "/tagged-tone-flac.b64")};
    if (!encoded.open(QIODevice::ReadOnly)) {
        return {};
    }
    const auto data = QByteArray::fromBase64(encoded.readAll());
    const auto path = (root / name).native();
    {
        std::ofstream output{std::filesystem::path{path}, std::ios::binary};
        output.write(data.data(), data.size());
    }
    TagLib::FLAC::File file{path.c_str()};
    auto properties = file.properties();
    properties.replace("TITLE", TagLib::String{title, TagLib::String::UTF8});
    properties.replace("ALBUM", TagLib::String{album, TagLib::String::UTF8});
    properties.replace("ARTIST", TagLib::String{"Björk", TagLib::String::UTF8});
    properties.replace("ALBUMARTIST", TagLib::String{"Björk", TagLib::String::UTF8});
    if (track_number.empty()) {
        properties.erase("TRACKNUMBER");
    } else {
        properties.replace("TRACKNUMBER", TagLib::String{track_number, TagLib::String::UTF8});
    }
    file.setProperties(properties);
    if (!file.save()) {
        return {};
    }
    return path;
}

persistence::LibraryQuery tracks(std::string text = {}) {
    persistence::LibraryQuery query;
    query.kind = persistence::LibraryEntryKind::track;
    query.text = std::move(text);
    return query;
}

QMenu* libraryMenu(LocalLibraryPanel* panel, const QModelIndex& index) {
    auto* tree = panel->findChild<QTreeView*>();
    tree->scrollTo(index);
    QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection,
                              Q_ARG(QPoint, tree->visualRect(index).center()));
    return panel->findChild<QMenu*>(QStringLiteral("local-library-context-menu"));
}

} // namespace

class LocalLibraryTest final : public QObject {
    Q_OBJECT
  private slots:
    void initTestCase();
    void rootsRetainOfflineMusicAndRawPaths();
    void aFolderAddedBackKeepsWhenItsTracksCame();
    void incrementalScanSearchAndPaging();
    void refreshRereadsNamedFilesWithoutAWalk();
    void scanWithinWalksOnlyThosePaths();
    void hiddenFilesAndFoldersAreNotTheLibrarys();
    void refreshDropsAVanishedFolderAndInventoryPages();
    void deletedSubfoldersArePrunedEvenByIncompleteScans();
    void aShareNotMountedKeepsItsFiles();
    void missingFilesOnARemountedShareArePruned();
    void aRemountedShareIsNotReadAgain();
    void aWatchersRefreshReadsOnlyWhatChanged();
    void deletionCleanupPagesWithoutChangingLists();
    void albumIdentityKeepsEditionsSeparate();
    void movesTakeTheLibraryRowAlong();
    void scanRetainsFieldRowsAndTechnicals();
    void denseMetadataDoesNotProduceFalseMissingMatches();
    void aScanOutlastsOtherWriters();
    void ratingsFollowContentIdentity();
    void scansOnlyOnRefresh();
    void queryModeFiltersAndCommitsResults();
    void databaseSearchOpensCachedRowsWithoutFiles();
    void dynamicRulesFollowIndexedTagsAndKeepRawPaths();
    void locateLoadsAdditionalTreePages();
    void cachedSearchTabsLoadCovers();
    void dragResolvesUnloadedPagesAndRawPaths();
    void trackNumbersAppearInTreeAndSearch();
    void albumCoversLoadAndRefresh();

  private:
    QTemporaryDir settings_directory_;
};

void LocalLibraryTest::rootsRetainOfflineMusicAndRawPaths() {
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto path = fixture(root, "raw-\xff.flac");
    QVERIFY(!path.empty());
    auto library = persistence::LocalLibrary::open(base / "state.sqlite");
    QVERIFY(library);
    QVERIFY(library->roots()->empty());
    QVERIFY(library->add_root(root.native()));
    QVERIFY(!library->add_root(root.native()));
    QVERIFY(!library->add_root(base.native()));
    QVERIFY(!library->add_root("relative"));
    persistence::LibraryScanProgress progress;
    QVERIFY(library->scan({}, progress));
    QCOMPARE(progress.indexed.load(), 1U);
    QCOMPARE(library->paths(tracks())->front(), path);
    QCOMPARE(library->query(tracks())->entries.front().available, 1U);
    std::filesystem::rename(root, base / "unplugged");
    persistence::LibraryScanProgress offline;
    QVERIFY(library->scan({}, offline));
    QVERIFY(!library->roots()->front().available);
    QCOMPARE(library->query(tracks())->entries.size(), 1U);
    QCOMPARE(library->query(tracks())->entries.front().available, 0U);
    QVERIFY(library->paths(tracks())->empty());
    std::filesystem::rename(base / "unplugged", root);
    persistence::LibraryScanProgress online;
    QVERIFY(library->scan({}, online));
    QCOMPARE(online.indexed.load(), 0U);
    QCOMPARE(library->query(tracks())->entries.front().available, 1U);
    QVERIFY(library->remove_root(root.native()));
    QVERIFY(library->query(tracks())->entries.empty());
    QVERIFY(std::filesystem::exists(std::filesystem::path{path}));
    // Qt's temporary-directory cleanup cannot round-trip a non-UTF-8 name.
    QVERIFY(std::filesystem::remove(std::filesystem::path{path}));
}

// A folder removed and added back -- by mistake, or to be scanned anew --
// brings its tracks back with the dates they first came, not the files'
// times or the scan's: the newest albums stay as they were.
void LocalLibraryTest::aFolderAddedBackKeepsWhenItsTracksCame() {
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto path = fixture(root, "song.flac");
    QVERIFY(!path.empty());
    const auto set_time = [&path](const std::int64_t seconds) {
        std::filesystem::last_write_time(
            path, std::filesystem::file_time_type::clock::from_sys(
                      std::chrono::sys_seconds{std::chrono::seconds{seconds}}));
    };
    constexpr std::int64_t came = 1'500'000'000;
    set_time(came);
    auto library = persistence::LocalLibrary::open(base / "state.sqlite");
    QVERIFY(library);
    QVERIFY(library->add_root(root.native()));
    persistence::LibraryScanProgress first;
    QVERIFY(library->scan({}, first));
    QCOMPARE(library->query(tracks())->entries.front().added, came);
    QCOMPARE(library->roots()->front().tracks, std::size_t{1});

    QVERIFY(library->remove_root(root.native()));
    QVERIFY(library->query(tracks())->entries.empty());
    set_time(came + 1'000'000);
    QVERIFY(library->add_root(root.native()));
    QCOMPARE(library->roots()->front().tracks, std::size_t{0});
    persistence::LibraryScanProgress again;
    QVERIFY(library->scan({}, again));
    QCOMPARE(library->query(tracks())->entries.front().added, came);
    QCOMPARE(library->roots()->front().tracks, std::size_t{1});
}

void LocalLibraryTest::incrementalScanSearchAndPaging() {
    QTemporaryDir temporary;
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto first = fixture(root, "01.flac", "Needle in a song");
    const auto second = fixture(root, "02.flac", "Other song");
    auto library = persistence::LocalLibrary::open(base / "state.sqlite");
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress first_scan;
    QVERIFY(library->scan({}, first_scan));
    QCOMPARE(first_scan.indexed.load(), 2U);
    QCOMPARE(library->query({})->entries.front().albums, 1U);
    persistence::LibraryScanProgress repeat;
    QVERIFY(library->scan({}, repeat));
    QCOMPARE(repeat.indexed.load(), 0U);
    QCOMPARE(library->query(tracks("BJÖRK needle"))->entries.size(), 1U);
    QVERIFY(library->query(tracks("needle absent"))->entries.empty());
    QVERIFY(library->query(tracks("%' OR 1=1 --"))->entries.empty());
    persistence::LibraryQuery albums;
    albums.kind = persistence::LibraryEntryKind::album;
    albums.text = "needle";
    QVERIFY(library->query(albums)->entries.empty());
    albums.text = "test björk";
    QCOMPARE(library->query(albums)->entries.size(), 1U);
    QCOMPARE(library->query(albums)->entries.front().tracks, 2U);
    // Every word in the album's artist, title or date: the year narrows it.
    QCOMPARE(library->query(albums)->entries.front().date, std::string{"2026"});
    albums.text = "björk 2026";
    QCOMPARE(library->query(albums)->entries.size(), 1U);
    albums.text = "test 26";
    QCOMPARE(library->query(albums)->entries.size(), 1U);
    albums.text = "björk 1999";
    QVERIFY(library->query(albums)->entries.empty());
    // A track by its title, artist, album or year; its own title kept apart
    // from how the tree labels it.
    const auto found_tracks = library->query(tracks("needle 2026"));
    QVERIFY(found_tracks && found_tracks->entries.size() == 1U);
    QCOMPARE(found_tracks->entries.front().title, std::string{"Needle in a song"});
    QCOMPARE(found_tracks->entries.front().date, std::string{"2026"});
    QVERIFY(library->query(tracks("needle 1999"))->entries.empty());
    auto page = tracks();
    page.limit = 1;
    const auto one = library->query(page);
    QVERIFY(one && one->more);
    page.offset = 1;
    const auto two = library->query(page);
    QVERIFY(two && !two->more);
    QVERIFY(one->entries.front().key != two->entries.front().key);
    std::filesystem::remove(std::filesystem::path{second});
    core::CancellationSource cancel;
    cancel.request_cancellation();
    persistence::LibraryScanProgress stopped;
    QVERIFY(library->scan(cancel.token(), stopped)->cancelled);
    QCOMPARE(library->paths(tracks())->size(), 2U);
    persistence::LibraryScanProgress missing;
    QVERIFY(library->scan({}, missing));
    QCOMPARE(library->paths(tracks())->size(), 1U);
    QCOMPARE(library->query(tracks())->entries.size(), 1U);
    QCOMPARE(fixture(root, "01.flac", "Changed title"), first);
    persistence::LibraryScanProgress changed;
    QVERIFY(library->scan({}, changed));
    QCOMPARE(changed.indexed.load(), 1U);
    QCOMPARE(library->query(tracks("Changed"))->entries.size(), 1U);
    std::filesystem::create_symlink(std::filesystem::path{first}, root / "alias.flac");
    persistence::LibraryScanProgress symlink;
    QVERIFY(library->scan({}, symlink));
    QCOMPARE(library->paths(tracks())->size(), 1U);
}

// Files tagged or moved from elsewhere -- by Trackknife, through a mount of
// the engine's music -- are re-read by name, without walking the library.
void LocalLibraryTest::refreshRereadsNamedFilesWithoutAWalk() {
    QTemporaryDir temporary;
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto first = fixture(root, "01.flac", "Old title");
    auto library = persistence::LocalLibrary::open(base / "state.sqlite");
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress scanned;
    QVERIFY(library->scan({}, scanned));
    QCOMPARE(library->query(tracks("Old"))->entries.size(), 1U);

    // Retagged: the new title, at once.
    QCOMPARE(fixture(root, "01.flac", "New title"), first);
    const auto retagged = library->refresh({first});
    QVERIFY(retagged && *retagged == 1U);
    QVERIFY(library->query(tracks("Old"))->entries.empty());
    QCOMPARE(library->query(tracks("New"))->entries.size(), 1U);

    // Moved: the old path goes, the new one comes, and a later scan agrees.
    const auto moved = (root / "02.flac").string();
    std::filesystem::rename(first, moved);
    const auto relocated = library->refresh({first, moved});
    QVERIFY(relocated && *relocated == 2U);
    QCOMPARE(library->paths(tracks())->size(), 1U);
    QCOMPARE(library->paths(tracks())->front(), moved);
    persistence::LibraryScanProgress again;
    QVERIFY(library->scan({}, again));
    QCOMPARE(again.indexed.load(), 0U);
    QCOMPARE(library->paths(tracks())->size(), 1U);

    // Outside every library folder: not the library's business.
    const auto elsewhere = fixture(base / "elsewhere", "03.flac", "Stray");
    const auto ignored = library->refresh({elsewhere});
    QVERIFY(ignored && *ignored == 0U);
    QCOMPARE(library->paths(tracks())->size(), 1U);
}

// melody-cli update PATH: a scan of only some folders. New files in them
// are read and gone ones dropped; what changed elsewhere in the root waits
// for a scan of that. A file is read by name, a path holding the root scans
// it whole, and one in no library folder is said back.
void LocalLibraryTest::scanWithinWalksOnlyThosePaths() {
    QTemporaryDir temporary;
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto kept = fixture(root / "Album", "01.flac", "Kept");
    const auto removed = fixture(root / "Album", "02.flac", "Removed");
    const auto other = fixture(root / "Other", "01.flac", "Other");
    // Starts like the folder's name, and is not in it.
    const auto sibling = fixture(root / "Album0", "01.flac", "Sibling");
    auto library = persistence::LocalLibrary::open(base / "state.sqlite");
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress scanned;
    QVERIFY(library->scan({}, scanned));
    QCOMPARE(library->paths(tracks())->size(), 4U);

    const auto added = fixture(root / "Album" / "CD2", "03.flac", "Added");
    std::filesystem::remove(removed);
    std::filesystem::remove(other);
    std::filesystem::remove(sibling);
    persistence::LibraryScanProgress within;
    auto outcome = library->scan({}, within, {(root / "Album").native() + "/"});
    QVERIFY(outcome && !outcome->incomplete && outcome->outside.empty());
    QCOMPARE(within.indexed.load(), 1U);
    auto paths = *library->paths(tracks());
    std::ranges::sort(paths);
    QCOMPARE(paths, (std::vector<std::string>{kept, added, sibling, other}));

    // A file, named: read without a walk.
    QCOMPARE(fixture(root / "Album", "01.flac", "Retagged"), kept);
    persistence::LibraryScanProgress file;
    outcome = library->scan({}, file, {kept});
    QVERIFY(outcome && outcome->outside.empty());
    QCOMPARE(library->query(tracks("Retagged"))->entries.size(), 1U);
    QCOMPARE(library->paths(tracks())->size(), 4U);

    // Outside: said, and nothing else touched.
    const auto stray = (base / "elsewhere").native();
    persistence::LibraryScanProgress outside;
    outcome = library->scan({}, outside, {stray});
    QVERIFY(outcome && outcome->outside == std::vector<std::string>{stray});
    QCOMPARE(library->paths(tracks())->size(), 4U);

    // Holding the root: all of it.
    persistence::LibraryScanProgress whole;
    outcome = library->scan({}, whole, {base.native()});
    QVERIFY(outcome && outcome->outside.empty());
    paths = *library->paths(tracks());
    std::ranges::sort(paths);
    QCOMPARE(paths, (std::vector<std::string>{kept, added}));
}

// A hidden file beside a track -- a sync tool's fragment, macOS's
// "._" file -- and anything in a hidden folder below the root is not
// indexed, by a scan or when named to refresh; a root in a hidden folder
// itself still is.
void LocalLibraryTest::hiddenFilesAndFoldersAreNotTheLibrarys() {
    QTemporaryDir temporary;
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / ".local" / "music";
    const auto track = fixture(root / "Album", "01 Song.flac", "Kept");
    static_cast<void>(fixture(root / "Album", ".CS080.01 Song.flac", "Fragment"));
    static_cast<void>(fixture(root / "Album", "._01 Song.flac", "AppleDouble"));
    static_cast<void>(fixture(root / ".Trash" / "Old", "02 Gone.flac", "Trashed"));
    auto library = persistence::LocalLibrary::open(base / "state.sqlite");
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress scanned;
    QVERIFY(library->scan({}, scanned));
    QCOMPARE(library->paths(tracks())->size(), 1U);
    QCOMPARE(library->paths(tracks())->front(), track);
    // Named to refresh, as a watcher names a new file: still not.
    const auto fragment = fixture(root / "Album", ".CS100.01 Song.flac", "Fragment");
    const auto trashed = fixture(root / ".Trash" / "Old", "03 Gone.flac", "Trashed");
    const auto refreshed = library->refresh({fragment, trashed});
    QVERIFY(refreshed && *refreshed == 0U);
    QCOMPARE(library->paths(tracks())->size(), 1U);

    QVERIFY(!core::is_audio_path("/m/.CS080.ers and Flies.m4a"));
    QVERIFY(!core::is_audio_path("/m/._Song.mp3"));
    QVERIFY(core::is_audio_path("/m/.hidden/Song.mp3"));
    QVERIFY(core::hidden_below_root("/m/root/.Trash/a.mp3", "/m/root"));
    QVERIFY(core::hidden_below_root("/m/root/a/.b", "/m/root/"));
    QVERIFY(!core::hidden_below_root("/home/u/.local/music/a.mp3", "/home/u/.local/music"));
    QVERIFY(!core::hidden_below_root("/m/root/a.b/c.mp3", "/m/root"));
}

// melody-watch sees a folder moved or deleted as a whole only as
// the folder -- its files are not reported one by one -- so the folder's
// path, gone, drops what was under it. And it compares what is indexed with
// what the NAS holds through inventory(), a page at a time.
void LocalLibraryTest::refreshDropsAVanishedFolderAndInventoryPages() {
    QTemporaryDir temporary;
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto kept = fixture(root / "Kept", "01.flac", "Kept");
    const auto first = fixture(root / "Album", "01.flac", "One");
    const auto second = fixture(root / "Album" / "CD2", "02.flac", "Two");
    // A sibling whose name starts like the folder's must not go with it.
    const auto sibling = fixture(root / "Album0", "03.flac", "Sibling");
    auto library = persistence::LocalLibrary::open(base / "state.sqlite");
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress scanned;
    QVERIFY(library->scan({}, scanned));
    QCOMPARE(library->paths(tracks())->size(), 4U);

    auto page = library->inventory(root.native(), {}, 2U);
    QVERIFY(page && page->entries.size() == 2U && page->more);
    const auto cursor = page->entries.back().raw_path;
    auto rest = library->inventory(root.native(), cursor, 10U);
    QVERIFY(rest && rest->entries.size() == 2U && !rest->more);
    QCOMPARE(rest->entries.front().raw_path > cursor, true);
    // As indexed: the size and time the files have, so a watcher that finds
    // them unchanged sends nothing.
    for (const auto* listed : {&page->entries, &rest->entries}) {
        for (const auto& entry : *listed) {
            QCOMPARE(entry.size, std::filesystem::file_size(entry.raw_path));
            QVERIFY(entry.modified_seconds > 0);
            QVERIFY(entry.available);
        }
    }
    auto album = library->inventory((root / "Album").native(), {}, 10U);
    QVERIFY(album && album->entries.size() == 2U);

    // The whole folder moved out of the library.
    std::filesystem::rename(root / "Album", base / "Album");
    const auto dropped = library->refresh({(root / "Album").native()});
    QVERIFY(dropped && *dropped == 2U);
    const auto left = library->paths(tracks());
    QCOMPARE(left->size(), 2U);
    QVERIFY(std::ranges::find(*left, kept) != left->end());
    QVERIFY(std::ranges::find(*left, sibling) != left->end());

    // A folder whose parent is gone too is not taken as deleted: that is a
    // share that is not there, not an empty one.
    std::filesystem::rename(base / "Album", root / "Album");
    QVERIFY(library->refresh({first, second}));
    QCOMPARE(library->paths(tracks())->size(), 4U);
    std::filesystem::rename(root / "Album", base / "Moved");
    const auto unseen = library->refresh({(root / "Missing" / "Album").native()});
    QVERIFY(unseen && *unseen == 0U);
    QCOMPARE(library->paths(tracks())->size(), 4U);
}

void LocalLibraryTest::deletedSubfoldersArePrunedEvenByIncompleteScans() {
    QTemporaryDir temporary;
    // As the library spells it: macOS's temporary folder is below a link
    // (/var to /private/var).
    const auto base = std::filesystem::canonical(temporary.path().toStdString());
    const auto root = base / "music";
    const auto removed = fixture(root / "removed", "01.flac", "Deleted", "Deleted album");
    const auto retained = fixture(root / "retained", "01.flac", "Kept", "Kept album");
    QVERIFY(!removed.empty() && !retained.empty());
    auto library = persistence::LocalLibrary::open(base / "state.sqlite");
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress initial;
    QVERIFY(library->scan({}, initial));
    QCOMPARE(library->query(tracks())->entries.size(), 2U);
    QCOMPARE(library->query({})->entries.front().albums, 2U);
    std::filesystem::remove_all(root / "removed");
    // Cancelled: nothing goes.
    core::CancellationSource cancel;
    cancel.request_cancellation();
    persistence::LibraryScanProgress stopped;
    QVERIFY(library->scan(cancel.token(), stopped)->cancelled);
    QCOMPARE(library->query(tracks())->entries.size(), 2U);
    // A failed probe makes the traversal incomplete: what is confirmed gone
    // goes all the same, what is there stays.
    {
        std::ofstream corrupt{root / "broken.flac"};
        corrupt << "not audio";
    }
    persistence::LibraryScanProgress partial;
    const auto incomplete = library->scan({}, partial);
    QVERIFY(incomplete && incomplete->incomplete);
    // Which file, and why.
    QCOMPARE(partial.failed.load(), 1U);
    QCOMPARE(incomplete->unreadable.size(), 1U);
    QCOMPARE(incomplete->unreadable.front().raw_path, (root / "broken.flac").native());
    QVERIFY(!incomplete->unreadable.front().reason.empty());
    QVERIFY(library->query(tracks("Deleted"))->entries.empty());
    QCOMPARE(library->query(tracks())->entries.size(), 1U);
    QCOMPARE(library->query(tracks())->entries.front().available, 1U);
    std::filesystem::remove(root / "broken.flac");
    persistence::LibraryScanProgress complete;
    const auto scanned = library->scan({}, complete);
    QVERIFY(scanned && !scanned->incomplete);
    QVERIFY(library->query(tracks("Deleted"))->entries.empty());
    QCOMPARE(library->paths(tracks())->front(), retained);
    persistence::LibraryQuery albums;
    albums.kind = persistence::LibraryEntryKind::album;
    QCOMPARE(library->query(albums)->entries.size(), 1U);
    // Offline roots retain their cached entries and recover on reconnection.
    std::filesystem::rename(root, base / "offline");
    persistence::LibraryScanProgress offline;
    QVERIFY(library->scan({}, offline));
    QCOMPARE(library->query(tracks())->entries.front().available, 0U);
    std::filesystem::rename(base / "offline", root);
    persistence::LibraryScanProgress online;
    QVERIFY(library->scan({}, online));
    QCOMPARE(library->paths(tracks())->front(), retained);
    // Removing the last album also removes empty artist/album groups.
    std::filesystem::remove_all(root / "retained");
    persistence::LibraryScanProgress empty;
    QVERIFY(library->scan({}, empty));
    QVERIFY(library->query(tracks())->entries.empty());
    QVERIFY(library->query(albums)->entries.empty());
    QVERIFY(library->query({})->entries.empty());
    QVERIFY(std::filesystem::is_directory(root));
}

// A mount table for a test -- "/" on a local disk and, unless
// `share` is empty, the library folder on a share of its own.
struct MountTable {
    std::filesystem::path table;
    explicit MountTable(std::filesystem::path path) : table{std::move(path)} {
        qputenv("MELODY_MOUNTINFO", QByteArray::fromStdString(table.native()));
    }
    ~MountTable() { qunsetenv("MELODY_MOUNTINFO"); }
    MountTable(const MountTable&) = delete;
    MountTable& operator=(const MountTable&) = delete;
    void write(const std::filesystem::path& share) const {
        std::ofstream out{table};
        out << "21 1 8:2 / / rw,relatime shared:1 - ext4 /dev/sda2 rw\n";
        if (!share.empty()) {
            out << "98 21 0:71 / " << share.native()
                << " rw,relatime shared:50 - cifs //nas/multimedia rw,vers=3.1.1\n";
        }
    }
};

// A share not mounted leaves its empty mountpoint; its files are
// kept, unavailable, and come back with it. Mounted again, a file deleted
// meanwhile goes; and once the folder is no mount at all, but its files are
// there, a file missing from it goes too.
void LocalLibraryTest::aShareNotMountedKeepsItsFiles() {
    QTemporaryDir temporary;
    // As the library spells it: macOS's temporary folder is below a link
    // (/var to /private/var).
    const auto base = std::filesystem::canonical(temporary.path().toStdString());
    const auto root = base / "music";
    const auto kept = fixture(root / "album", "01.flac", "Kept", "Album");
    const auto deleted = fixture(root / "album", "02.flac", "Deleted", "Album");
    const auto later = fixture(root / "other", "01.flac", "Later", "Other");
    QVERIFY(!kept.empty() && !deleted.empty() && !later.empty());
    const MountTable mounts{base / "mountinfo"};
    mounts.write(std::filesystem::canonical(root));
    auto library = persistence::LocalLibrary::open(base / "state.sqlite");
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress initial;
    QVERIFY(library->scan({}, initial));
    QCOMPARE(library->paths(tracks())->size(), 3U);

    // Not mounted: the mountpoint is there, and empty.
    mounts.write({});
    std::filesystem::rename(root / "album", base / "album");
    std::filesystem::rename(root / "other", base / "other");
    persistence::LibraryScanProgress unmounted;
    QVERIFY(library->scan({}, unmounted));
    QCOMPARE(library->query(tracks())->entries.size(), 3U);
    QVERIFY(library->paths(tracks())->empty());

    // Mounted again, one file deleted meanwhile.
    mounts.write(std::filesystem::canonical(root));
    std::filesystem::rename(base / "album", root / "album");
    std::filesystem::rename(base / "other", root / "other");
    std::filesystem::remove(deleted);
    persistence::LibraryScanProgress remounted;
    QVERIFY(library->scan({}, remounted));
    QCOMPARE(remounted.indexed.load(), 0U);
    QVERIFY(library->query(tracks("Deleted"))->entries.empty());
    QCOMPARE(library->paths(tracks())->size(), 2U);

    // No mount any more, its files there: one missing from it goes.
    mounts.write({});
    std::filesystem::remove_all(root / "other");
    persistence::LibraryScanProgress local;
    QVERIFY(library->scan({}, local));
    QVERIFY(library->query(tracks("Later"))->entries.empty());
    QCOMPARE(library->paths(tracks())->size(), 1U);
    QCOMPARE(library->paths(tracks())->front(), kept);
}

// A share mounted again is often given another device number; its
// files are seen on that one, and one deleted meanwhile is confirmed gone on
// it -- where nothing of the old device is seen, nothing is.
void LocalLibraryTest::missingFilesOnARemountedShareArePruned() {
    QTemporaryDir temporary;
    // As the library spells it: macOS's temporary folder is below a link
    // (/var to /private/var).
    const auto base = std::filesystem::canonical(temporary.path().toStdString());
    const auto root = base / "music";
    const auto kept = fixture(root / "album" / "CD 1", "01.flac", "Kept", "Album");
    const auto gone = fixture(root / "album" / "CD 2", "01.flac", "Gone", "Album");
    QVERIFY(!kept.empty() && !gone.empty());
    auto library = persistence::LocalLibrary::open(base / "state.sqlite");
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress initial;
    QVERIFY(library->scan({}, initial));
    QCOMPARE(library->query(tracks())->entries.size(), 2U);
    // Stored as seen on the share's device before it was mounted again.
    sqlite3* db = nullptr;
    QCOMPARE(sqlite3_open((base / "state.sqlite").c_str(), &db), SQLITE_OK);
    QCOMPARE(sqlite3_exec(db,
                          "UPDATE local_library_tracks SET revision="
                          "'2:18446744073709551615' || substr(revision,instr(substr(revision,3),"
                          "':')+2)",
                          nullptr, nullptr, nullptr),
             SQLITE_OK);
    sqlite3_close(db);
    std::filesystem::remove_all(root / "album" / "CD 2");
    persistence::LibraryScanProgress again;
    const auto scanned = library->scan({}, again);
    QVERIFY(scanned && !scanned->incomplete);
    QVERIFY(library->query(tracks("Gone"))->entries.empty());
    QCOMPARE(library->paths(tracks())->size(), 1U);
    QCOMPARE(library->paths(tracks())->front(), kept);
}

// A share mounted again is often given another device number, and on sshfs,
// or SMB without server inode numbers, its files new inodes; otherwise as
// they were, they are not read again for it -- the rows take
// what is observed now and the refresh stays as fast as any other.
void LocalLibraryTest::aRemountedShareIsNotReadAgain() {
    QTemporaryDir temporary;
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto first = fixture(root / "album", "01.flac", "First", "Album");
    const auto second = fixture(root / "album", "02.flac", "Second", "Album");
    QVERIFY(!first.empty() && !second.empty());
    auto library = persistence::LocalLibrary::open(base / "state.sqlite");
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress initial;
    QVERIFY(library->scan({}, initial));
    QCOMPARE(initial.indexed.load(), 2U);
    sqlite3* db = nullptr;
    QCOMPARE(sqlite3_open((base / "state.sqlite").c_str(), &db), SQLITE_OK);
    const auto revisions = [db] {
        std::vector<std::string> found;
        sqlite3_stmt* statement = nullptr;
        sqlite3_prepare_v2(db, "SELECT revision FROM local_library_tracks ORDER BY raw_path", -1,
                           &statement, nullptr);
        while (sqlite3_step(statement) == SQLITE_ROW) {
            found.emplace_back(reinterpret_cast<const char*>(sqlite3_column_text(statement, 0)));
        }
        sqlite3_finalize(statement);
        return found;
    };
    const auto before = revisions();
    QCOMPARE(sqlite3_exec(db,
                          "UPDATE local_library_tracks SET revision="
                          "'2:18446744073709551615:4242' || substr(substr(revision,3),"
                          "instr(substr(substr(revision,3),instr(substr(revision,3),':')+1),"
                          "':')+instr(substr(revision,3),':'))",
                          nullptr, nullptr, nullptr),
             SQLITE_OK);
    QVERIFY(revisions() != before);
    QVERIFY(revisions().front().starts_with("2:18446744073709551615:4242:"));
    persistence::LibraryScanProgress again;
    const auto scanned = library->scan({}, again);
    QVERIFY(scanned && !scanned->incomplete);
    QCOMPARE(again.indexed.load(), 0U);
    QCOMPARE(revisions(), before);
    sqlite3_close(db);
    QCOMPARE(library->paths(tracks())->size(), 2U);
    QCOMPARE(library->query(tracks("First"))->entries.size(), 1U);
}

// A watcher's report of a file indexed as it is now -- one read
// and closed unwritten -- reads nothing; one changed since is read.
void LocalLibraryTest::aWatchersRefreshReadsOnlyWhatChanged() {
    QTemporaryDir temporary;
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto path = fixture(root, "01.flac", "Watched");
    QVERIFY(!path.empty());
    auto library = persistence::LocalLibrary::open(base / "state.sqlite");
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress initial;
    QVERIFY(library->scan({}, initial));
    QCOMPARE(library->refresh({path}, {}, true), 0U);
    QCOMPARE(library->refresh({path}), 1U);
    std::filesystem::last_write_time(path, std::filesystem::last_write_time(path) +
                                               std::chrono::seconds{5});
    QCOMPARE(library->refresh({path}, {}, true), 1U);
    QCOMPARE(library->refresh({path}, {}, true), 0U);
    std::filesystem::remove(path);
    QCOMPARE(library->refresh({path}, {}, true), 1U);
    QVERIFY(library->query(tracks("Watched"))->entries.empty());
}

void LocalLibraryTest::deletionCleanupPagesWithoutChangingLists() {
    QTemporaryDir temporary;
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto source = fixture(root, "raw-\xff.flac");
    QVERIFY(!source.empty());
    for (int row = 0; row < 205; ++row) {
        std::filesystem::copy_file(std::filesystem::path{source},
                                   root / (std::to_string(row) + ".flac"));
    }
    auto repository = persistence::ListRepository::open(base / "state.sqlite");
    QVERIFY(repository);
    const auto list_id = core::StableId::random();
    persistence::EngineListItem item;
    item.raw_path = source;
    auto second = item;
    second.entry_id = core::StableId::random();
    QVERIFY(repository->save_engine_list(list_id, "Saved", persistence::EngineListKind::saved,
                                         {item, second}, 0U, 1'000));
    const auto saved = repository->load_engine_list(list_id);
    QVERIFY(saved && *saved);
    auto library = persistence::LocalLibrary::open(base / "state.sqlite");
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress initial;
    QVERIFY(library->scan({}, initial));
    QCOMPARE(library->paths(tracks())->size(), 206U);
    // Keep the same root directory, as on a mounted collection with all albums deleted.
    for (const auto& entry : std::filesystem::directory_iterator{root}) {
        std::filesystem::remove(entry.path());
    }
    persistence::LibraryScanProgress clean;
    QVERIFY(library->scan({}, clean));
    QVERIFY(library->query(tracks())->entries.empty());
    QCOMPARE(repository->load_engine_list(list_id), saved);
}

void LocalLibraryTest::albumIdentityKeepsEditionsSeparate() {
    QTemporaryDir temporary;
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto first = fixture(root / "edition-a", "01.flac");
    const auto second = fixture(root / "edition-b", "01.flac");
    auto library = persistence::LocalLibrary::open(base / "state.sqlite");
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress progress;
    QVERIFY(library->scan({}, progress));
    persistence::LibraryQuery albums;
    albums.kind = persistence::LibraryEntryKind::album;
    QCOMPARE(library->query(albums)->entries.size(), 2U);
    for (const auto& path : {first, second}) {
        TagLib::FLAC::File file{path.c_str()};
        auto properties = file.properties();
        properties.replace("MUSICBRAINZ_ALBUMID",
                           TagLib::String{"9e181c7e-6df1-4cb0-82ac-77d2be9a3c70"});
        file.setProperties(properties);
        QVERIFY(file.save());
    }
    persistence::LibraryScanProgress refresh;
    QVERIFY(library->scan({}, refresh));
    const auto grouped = library->query(albums);
    QVERIFY(grouped);
    QCOMPARE(grouped->entries.size(), 1U);
    QCOMPARE(grouped->entries.front().tracks, 2U);
}

// A move takes the file's library row along, in the transaction that
// journals it; replayed, nothing more happens; moved outside every root, the
// row goes.
void LocalLibraryTest::movesTakeTheLibraryRowAlong() {
    QTemporaryDir temporary;
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto source = fixture(root, "01.flac");
    auto library = persistence::LocalLibrary::open(base / "state.sqlite");
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress progress;
    QVERIFY(library->scan({}, progress));
    auto repository = persistence::ListRepository::open(base / "state.sqlite");
    QVERIFY(repository);
    const auto previous = core::observe_local_source_revision(source);
    QVERIFY(previous);
    const auto target = (root / "renamed.flac").native();
    std::filesystem::rename(std::filesystem::path{source}, std::filesystem::path{target});
    persistence::LocalSourceRelocation relocation{.operation_id = core::StableId::random(),
                                                  .source_reference = source,
                                                  .target_reference = target,
                                                  .previous_revision = *previous,
                                                  .published_revision =
                                                      *core::observe_local_source_revision(target),
                                                  .published_document = std::nullopt};
    QVERIFY(repository->relocate_local_source(relocation));
    QCOMPARE(library->paths(tracks())->front(), target);
    QVERIFY(repository->relocate_local_source(relocation)->already_applied);
    const auto outside = (base / "outside.flac").native();
    std::filesystem::rename(std::filesystem::path{target}, std::filesystem::path{outside});
    relocation.operation_id = core::StableId::random();
    relocation.source_reference = target;
    relocation.target_reference = outside;
    QVERIFY(repository->relocate_local_source(relocation));
    QVERIFY(library->query(tracks())->entries.empty());
}

// The scan retains every bounded tag value in the field table
// (original bytes beside the normalized form) and the probed technical
// properties as typed columns; the reindex-once revision prefix backfills
// rows written before migration 30 on the next Refresh.
void LocalLibraryTest::denseMetadataDoesNotProduceFalseMissingMatches() {
    QTemporaryDir temporary;
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto tagged = fixture(root, "tagged.flac");
    const auto missing = fixture(root, "missing.flac");
    {
        TagLib::FLAC::File file{tagged.c_str()};
        auto properties = file.properties();
        for (int index = 0; index < 90; ++index) {
            properties.replace(TagLib::String{"A" + std::to_string(index)},
                               TagLib::String{"value"});
        }
        properties.replace("REPLAYGAIN_ALBUM_GAIN", TagLib::String{"-9.25 dB"});
        TagLib::StringList genres;
        for (int index = 0; index < 40; ++index)
            genres.append(TagLib::String{"Genre" + std::to_string(index)});
        properties.replace("GENRE", genres);
        properties.replace("ZZLONG", TagLib::String{std::string(4096, 'x')});
        file.setProperties(properties);
        QVERIFY(file.save());
    }
    {
        TagLib::FLAC::File file{missing.c_str()};
        auto properties = file.properties();
        properties.erase("REPLAYGAIN_ALBUM_GAIN");
        file.setProperties(properties);
        QVERIFY(file.save());
    }
    const auto database = base / "state.sqlite";
    auto library = persistence::LocalLibrary::open(database);
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress progress;
    QVERIFY(library->scan({}, progress));
    auto query = query::compile_tkq("REPLAYGAIN_ALBUM_GAIN MISSING");
    QVERIFY(query);
    QCOMPARE(*library->filter_paths(*query), std::vector<std::string>{missing});
    auto last_genre = query::compile_tkq("genre IS Genre39");
    QVERIFY(last_genre);
    QCOMPARE(*library->filter_paths(*last_genre), std::vector<std::string>{tagged});
    auto long_value = query::compile_tkq("ZZLONG PRESENT");
    QVERIFY(long_value);
    QCOMPARE(*library->filter_paths(*long_value), std::vector<std::string>{tagged});
}

void LocalLibraryTest::scanRetainsFieldRowsAndTechnicals() {
    QTemporaryDir temporary;
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto path = fixture(root, "01.flac", "Substrate song");
    QVERIFY(!path.empty());
    {
        TagLib::FLAC::File file{path.c_str()};
        auto properties = file.properties();
        properties.replace("GENRE", TagLib::String{"Jazz", TagLib::String::UTF8});
        properties.insert("GENRE", TagLib::String{"BEBOP", TagLib::String::UTF8});
        properties.replace("REPLAYGAIN_TRACK_GAIN", TagLib::String{"-6.02 dB"});
        file.setProperties(properties);
        QVERIFY(file.save());
    }
    auto library = persistence::LocalLibrary::open(base / "state.sqlite");
    QVERIFY(library);
    QVERIFY(library->add_root(root.native()).has_value());
    persistence::LibraryScanProgress progress;
    QVERIFY(library->scan({}, progress).has_value());
    QCOMPARE(progress.indexed.load(), 1U);

    sqlite3* db = nullptr;
    QCOMPARE(sqlite3_open((base / "state.sqlite").c_str(), &db), SQLITE_OK);
    // Captured by reference: the backfill section below closes and
    // reopens the connection.
    const auto rows = [&db](const char* sql) {
        sqlite3_stmt* statement = nullptr;
        QList<QByteArray> values;
        if (sqlite3_prepare_v2(db, sql, -1, &statement, nullptr) == SQLITE_OK) {
            while (sqlite3_step(statement) == SQLITE_ROW) {
                values.push_back(
                    QByteArray{static_cast<const char*>(sqlite3_column_blob(statement, 0)),
                               sqlite3_column_bytes(statement, 0)});
            }
        }
        sqlite3_finalize(statement);
        return values;
    };
    // Multi-value field rows keep demuxer order and original spelling.
    QCOMPARE(rows("SELECT value FROM local_library_fields WHERE canonical_name='genre' "
                  "ORDER BY position"),
             (QList<QByteArray>{"Jazz", "BEBOP"}));
    QCOMPARE(rows("SELECT value_lower FROM local_library_fields WHERE canonical_name='genre' "
                  "ORDER BY position"),
             (QList<QByteArray>{"jazz", "bebop"}));
    QCOMPARE(rows("SELECT value FROM local_library_fields "
                  "WHERE canonical_name='replaygaintrackgain'"),
             (QList<QByteArray>{"-6.02 dB"}));
    // Technical columns come from the probe the scan already runs.
    QCOMPARE(rows("SELECT codec_name FROM local_library_tracks"), (QList<QByteArray>{"flac"}));
    QVERIFY(!rows("SELECT sample_rate FROM local_library_tracks WHERE sample_rate>0").isEmpty());
    QVERIFY(!rows("SELECT bits FROM local_library_tracks WHERE bits=16").isEmpty());
    QVERIFY(!rows("SELECT channels FROM local_library_tracks WHERE channels>0").isEmpty());
    QVERIFY(!rows("SELECT duration_ms FROM local_library_tracks WHERE duration_ms>0").isEmpty());

    // A pre-migration row (old revision format, no field rows) reindexes on
    // the next Refresh even though the file itself is unchanged.
    QCOMPARE(sqlite3_exec(db,
                          "UPDATE local_library_tracks SET revision=substr(revision,3);"
                          "DELETE FROM local_library_fields",
                          nullptr, nullptr, nullptr),
             SQLITE_OK);
    sqlite3_close(db);
    persistence::LibraryScanProgress backfill;
    QVERIFY(library->scan({}, backfill).has_value());
    QCOMPARE(backfill.indexed.load(), 1U);
    QCOMPARE(sqlite3_open((base / "state.sqlite").c_str(), &db), SQLITE_OK);
    QCOMPARE(rows("SELECT value FROM local_library_fields WHERE canonical_name='genre' "
                  "ORDER BY position"),
             (QList<QByteArray>{"Jazz", "BEBOP"}));
    sqlite3_close(db);
}

// The engine writes its database while a scan runs -- playback state,
// history, ratings. A scan reading the library from a snapshot older than
// those writes could not write after them: it stopped at "database is
// locked", and the rest of the library went unread.
void LocalLibraryTest::aScanOutlastsOtherWriters() {
    QTemporaryDir temporary;
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    for (int index = 0; index < 120; ++index) {
        const auto name = QStringLiteral("%1.flac").arg(index, 3, 10, QLatin1Char('0'));
        QVERIFY(!fixture(root, name.toStdString(), "Before").empty());
    }
    const auto database = base / "state.sqlite";
    auto library = persistence::LocalLibrary::open(database);
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress first;
    QVERIFY(library->scan({}, first).has_value());
    // Every other file changed: the walk goes on past them while they are read.
    for (int index = 0; index < 120; index += 2) {
        const auto name = QStringLiteral("%1.flac").arg(index, 3, 10, QLatin1Char('0'));
        QVERIFY(!fixture(root, name.toStdString(), "After").empty());
    }

    sqlite3* other = nullptr;
    QCOMPARE(sqlite3_open(database.c_str(), &other), SQLITE_OK);
    sqlite3_busy_timeout(other, 5'000);
    QCOMPARE(sqlite3_exec(other, "PRAGMA synchronous=NORMAL", nullptr, nullptr, nullptr),
             SQLITE_OK);
    QCOMPARE(
        sqlite3_exec(other, "CREATE TABLE elsewhere(value INTEGER)", nullptr, nullptr, nullptr),
        SQLITE_OK);
    std::atomic<bool> scanning{true};
    std::thread writer{[&] {
        while (scanning) {
            sqlite3_exec(other, "INSERT INTO elsewhere VALUES(1)", nullptr, nullptr, nullptr);
            // Yield briefly so the concurrent writer advances the WAL snapshot
            // continuously without starving SQLite's busy timeout on slow I/O.
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
    }};
    persistence::LibraryScanProgress second;
    const auto scanned = library->scan({}, second);
    scanning = false;
    writer.join();
    sqlite3_close(other);
    QVERIFY2(scanned.has_value(), scanned ? "" : scanned.error().message.c_str());
    QVERIFY(!scanned->incomplete);
    QCOMPARE(second.indexed.load(), 60U);
    QCOMPARE(library->query(tracks("After"))->entries.size(), 60U);
}

void LocalLibraryTest::ratingsFollowContentIdentity() {
    // The identity hashes must stay byte-compatible with the Melody
    // server (sha256 over NUL-joined normalized fields, lowercase hex).
    QCOMPARE(persistence::track_rating_hash("Slayer", "Divine Intervention", "Killing Fields", 1),
             std::string{"14bc899daabc68458c8d37c3ea54321e9acff3e66fddde3de11f5fd5118a3572"});
    QCOMPARE(persistence::album_rating_hash("Slayer", "Divine Intervention", "1994"),
             std::string{"db4f9711c1c421acbce7ffb1e9f7ceb2a8e4d33f22912dc0c7419f74403c990e"});
    QCOMPARE(core::sha256_hex(""),
             std::string{"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"});
    QCOMPARE(core::sha256_hex("abc"),
             std::string{"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"});
    QCOMPARE(core::sha256_hex(std::string(56U, 'a')),
             std::string{"b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a"});
    QCOMPARE(core::sha256_hex(std::string(200U, 'a')),
             std::string{"c2a908d98f5df987ade41b5fce213067efbcc21ef2240212a41e54b5e7c28ae5"});

    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto path = fixture(root, "rated.flac");
    QVERIFY(!path.empty());
    auto library = persistence::LocalLibrary::open(base / "state.sqlite");
    QVERIFY(library);
    QVERIFY(library->add_root(root.native()));
    persistence::LibraryScanProgress progress;
    QVERIFY(library->scan({}, progress));

    const auto track_hash = persistence::track_rating_hash("Björk", "Test album", "First song", 3);
    // The album identity carries the fixture's tagged year, matching
    // Melody's year-only date normalization.
    const auto album_hash = persistence::album_rating_hash("Björk", "Test album", "2026");
    auto page = library->query(tracks());
    QVERIFY(page);
    QCOMPARE(page->entries.front().rating_hash, track_hash);
    QCOMPARE(page->entries.front().rating, 0U);

    const auto document = metadata::read_local_metadata(path);
    QVERIFY(document);
    const auto identity = persistence::rating_identity(document->document, path);
    QCOMPARE(identity.track_hash, track_hash);
    QCOMPARE(identity.album_hash, album_hash);

    QVERIFY(library->set_rating(track_hash, false, 8U));
    QVERIFY(library->set_rating(album_hash, true, 6U));
    QVERIFY(!library->set_rating(track_hash, false, 11U));
    QVERIFY(!library->set_rating("not-a-hash", false, 5U));
    QCOMPARE(library->query(tracks())->entries.front().rating, 8U);
    persistence::LibraryQuery albums;
    albums.kind = persistence::LibraryEntryKind::album;
    QCOMPARE(library->query(albums)->entries.front().rating_hash, album_hash);
    QCOMPARE(library->query(albums)->entries.front().rating, 6U);
    QCOMPARE(*library->ratings({track_hash, album_hash, std::string(64U, '0')}),
             (std::vector<unsigned>{8U, 6U, 0U}));

    // Ratings are query targets. The pseudo-fields push into SQL,
    // evaluate in expression predicates, and shadow same-named tags.
    const auto filtered_paths = [&](const char* source) {
        const auto compiled = query::compile_tkq(source);
        if (!compiled) {
            return std::vector<std::string>{};
        }
        auto paths = library->filter_paths(*compiled);
        return paths ? *paths : std::vector<std::string>{};
    };
    QCOMPARE(filtered_paths("rating GREATER 7"), std::vector<std::string>{path});
    QCOMPARE(filtered_paths("rating EQUAL 8"), std::vector<std::string>{path});
    QCOMPARE(filtered_paths("rating LESS 8"), std::vector<std::string>{});
    QCOMPARE(filtered_paths("rating PRESENT"), std::vector<std::string>{path});
    QCOMPARE(filtered_paths("albumrating EQUAL 6"), std::vector<std::string>{path});
    QCOMPARE(filtered_paths("albumrating GREATER 6"), std::vector<std::string>{});
    QCOMPARE(filtered_paths("\"$info(rating)\" EQUAL 8"), std::vector<std::string>{path});

    // A rescan recomputes hashes from unchanged tags, so the rating stays.
    persistence::LibraryScanProgress rescan;
    QVERIFY(library->scan({}, rescan));
    QCOMPARE(library->query(tracks())->entries.front().rating, 8U);

    // Unrating deletes the stored row instead of keeping a zero.
    QVERIFY(library->set_rating(track_hash, false, 0U));
    QCOMPARE(library->query(tracks())->entries.front().rating, 0U);
    QCOMPARE(library->ratings({track_hash})->front(), 0U);
    QCOMPARE(filtered_paths("rating MISSING"), std::vector<std::string>{path});
    QCOMPARE(filtered_paths("rating PRESENT"), std::vector<std::string>{});

    // Retagged -- by Melody or another program -- a track and its album take
    // their ratings to the identities their new tags give them.
    QVERIFY(library->set_rating(track_hash, false, 5U));
    QCOMPARE(fixture(root, "rated.flac", "First song (live)", "Test album (deluxe)"), path);
    persistence::LibraryScanProgress retagged;
    QVERIFY(library->scan({}, retagged));
    const auto new_track =
        persistence::track_rating_hash("Björk", "Test album (deluxe)", "First song (live)", 3);
    const auto new_album = persistence::album_rating_hash("Björk", "Test album (deluxe)", "2026");
    QCOMPARE(library->query(tracks())->entries.front().rating_hash, new_track);
    QCOMPARE(*library->ratings({new_track, new_album, track_hash, album_hash}),
             (std::vector<unsigned>{5U, 6U, 0U, 0U}));
}

// Settings in a directory of the test's own: the engine a case starts is
// named there, and never in a real configuration.
void LocalLibraryTest::initTestCase() {
    QVERIFY(settings_directory_.isValid());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings_directory_.path());
    QCoreApplication::setOrganizationName(QStringLiteral("TrackknifeLibraryTests"));
}

// A library is read when asked, never on its own: a refresh of the view
// scans nothing.
void LocalLibraryTest::scansOnlyOnRefresh() {
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    QVERIFY(!fixture(root, "01.flac").empty());
    const auto database = base / "lists.sqlite";
    auto library = persistence::LocalLibrary::open(database);
    QVERIFY(library && library->add_root(root.native()));

    // The catalogue is an engine's, here one on this database.
    testing::TestEngine catalogues_engine;
    QVERIFY2(catalogues_engine.start(std::filesystem::path{database}.parent_path()),
             catalogues_engine.log().constData());
    CatalogueSource catalogues;
    LocalLibraryPanel panel{catalogues};
    auto* button = panel.findChild<QToolButton*>(QStringLiteral("local-library-scan"));
    QVERIFY(button);
    // Accelerate any timers so an accidental periodic scanner is exercised.
    for (auto* timer : panel.findChildren<QTimer*>()) {
        timer->setInterval(10);
    }
    panel.refreshLibrary();
    QTest::qWait(100);
    QVERIFY(!panel.property("scanning").toBool());
    QVERIFY(library->paths(tracks())->empty());

    button->click();
    QTRY_COMPARE(library->paths(tracks())->size(), 1U);
    QTRY_VERIFY(!panel.property("scanning").toBool());
    panel.stop();
}

void LocalLibraryTest::locateLoadsAdditionalTreePages() {
    QTemporaryDir temporary;
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto path = fixture(root, "01.flac");
    const auto database = base / "lists.sqlite";
    auto library = persistence::LocalLibrary::open(database);
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress progress;
    QVERIFY(library->scan({}, progress));
    sqlite3* db = nullptr;
    QCOMPARE(sqlite3_open(database.c_str(), &db), SQLITE_OK);
    // Fill both the artist and album levels beyond the 200-row page boundary.
    const char* insert = R"SQL(
        WITH RECURSIVE numbers(n) AS (SELECT 1 UNION ALL SELECT n+1 FROM numbers WHERE n<410)
        INSERT INTO local_library_tracks(raw_path,root,revision,title,artist,album,album_key,
            release_id,date,disc,track,search_track,search_album,available,seen)
        SELECT CAST(t.raw_path || n AS BLOB),root,revision,title,
            CASE WHEN n<=205 THEN 'A artist ' || n ELSE artist END,
            'A album ' || n,'page-' || n,release_id,date,disc,track,search_track,search_album,available,seen
        FROM local_library_tracks t CROSS JOIN numbers
    )SQL";
    QCOMPARE(sqlite3_exec(db, insert, nullptr, nullptr, nullptr), SQLITE_OK);
    sqlite3_close(db);
    // The catalogue is an engine's, here one on this database.
    testing::TestEngine catalogues_engine;
    QVERIFY2(catalogues_engine.start(std::filesystem::path{database}.parent_path()),
             catalogues_engine.log().constData());
    CatalogueSource catalogues;
    LocalLibraryPanel panel{catalogues};
    panel.show();
    auto* tree = panel.findChild<QTreeView*>();
    // Each level whole, in one load: nothing waits behind a "Show more…" row.
    // Looked at before locating, which follows such rows by itself.
    const auto shows_more = [tree](const QModelIndex& parent) {
        for (int row = 0; row < tree->model()->rowCount(parent); ++row) {
            if (tree->model()->index(row, 0, parent).data().toString() ==
                QStringLiteral("Show more…")) {
                return true;
            }
        }
        return false;
    };
    QTRY_VERIFY(tree->model()->rowCount() > 200);
    QVERIFY(!shows_more({}));
    panel.locatePath(path, true);
    QTRY_VERIFY(tree->currentIndex().data().toString().contains(QStringLiteral("Test album")));
    QVERIFY(tree->currentIndex().parent().data().toString().contains(QStringLiteral("Björk")));
    QVERIFY(tree->model()->rowCount() > 200);
    QVERIFY(tree->model()->rowCount(tree->currentIndex().parent()) > 200);
    QVERIFY(!shows_more(tree->currentIndex().parent()));
    QVERIFY(!panel.property("scanning").toBool());
    panel.stop();
}

void LocalLibraryTest::cachedSearchTabsLoadCovers() {
    QTemporaryDir temporary;
    const auto old_data = qgetenv("XDG_DATA_HOME");
    qputenv("XDG_DATA_HOME", temporary.path().toUtf8());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temporary.path());
    QCoreApplication::setOrganizationName(QStringLiteral("TrackknifeLibraryTests"));
    QCoreApplication::setApplicationName(QStringLiteral("CachedSearchCovers"));
    QSettings{}.clear();
    // The window's library is an engine's, on the window's data.
    testing::TestEngine engine;
    QVERIFY2(engine.start(), engine.log().constData());
    const auto root = std::filesystem::path{temporary.path().toStdString()} / "music";
    QVERIFY(!fixture(root, "01.flac").empty());
    QVERIFY(!fixture(root, "02.flac").empty());
    QImage cover{64, 64, QImage::Format_RGB32};
    cover.fill(Qt::green);
    QVERIFY(cover.save(QString::fromStdString((root / "cover.png").native())));
    {
        BenchMainWindow window;
        window.show();
        QTRY_VERIFY(window.findChild<LocalLibraryPanel*>() != nullptr);
        auto* panel = window.findChild<LocalLibraryPanel*>();
        panel->addRoot(root.native());
        QTRY_COMPARE(panel->findChild<QLabel*>(QStringLiteral("local-library-status"))->text(),
                     QStringLiteral("Folder added. Press Refresh to scan for music."));
        panel->findChild<QToolButton*>(QStringLiteral("local-library-scan"))->click();
        QTRY_VERIFY(!panel->property("scanning").toBool());
        auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
        QVERIFY(tabs);
        const auto count = tabs->count();
        panel->findChild<QLineEdit*>(QStringLiteral("local-library-search"))
            ->setText(QStringLiteral("Test album"));
        panel->commitSearch();
        QTRY_COMPARE(tabs->count(), count + 1);
        auto* view = qobject_cast<QTableView*>(tabs->currentWidget());
        QVERIFY(view);
        auto* model = qobject_cast<LocalListModel*>(view->model());
        // Open at once, filled as the results come.
        QTRY_VERIFY(model && model->rowCount() == 2);
        QVERIFY(model->rows()[0].probed && model->rows()[0].technicals);
        QVERIFY(model->rows()[0].source_revision);
        QCOMPARE(model->rows()[0].metadata.fields.front().provenance,
                 metadata::FieldProvenance::cached_snapshot);
        QTRY_VERIFY(model->hasArtwork(model->groupKey(0)));
        auto* tree = panel->findChild<QTreeView*>();
        for (const bool album : {false, true}) {
            const auto position = view->visualRect(model->index(1, 0)).center();
            QVERIFY(QMetaObject::invokeMethod(view, "customContextMenuRequested",
                                              Qt::DirectConnection, Q_ARG(QPoint, position)));
            auto* menu = window.findChild<QMenu*>(QStringLiteral("bench-track-context-menu"));
            QVERIFY(menu);
            auto* locate =
                menu->findChild<QAction*>(album ? QStringLiteral("action-local-locate-album")
                                                : QStringLiteral("action-local-locate-artist"));
            QVERIFY(locate && locate->isEnabled());
            locate->trigger();
            menu->close();
            QTRY_VERIFY(tree->currentIndex().data().toString().contains(
                album ? QStringLiteral("Test album") : QStringLiteral("Björk")));
            QCOMPARE(window.findChild<QTabBar*>(QStringLiteral("bench-local-source-tabs"))
                         ->currentIndex(),
                     1);
            QCOMPARE(model->rowCount(), 2);
            QVERIFY(!panel->property("scanning").toBool());
        }
        panel->locatePath("/not-indexed.flac", true);
        QTRY_VERIFY(panel->findChild<QLabel*>(QStringLiteral("local-library-status"))
                        ->text()
                        .contains(QStringLiteral("not in the local library")));
    }
    qputenv("XDG_DATA_HOME", old_data);
}

void LocalLibraryTest::dynamicRulesFollowIndexedTagsAndKeepRawPaths() {
    QTemporaryDir temporary;
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto alpha = fixture(root, "raw-\xff.flac", "Alpha");
    QVERIFY(!alpha.empty());
    const auto database = base / "lists.sqlite";
    auto library = persistence::LocalLibrary::open(database);
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress progress;
    QVERIFY(library->scan({}, progress));
    // As the engine picks, here in this process on this database.
    DynamicPlaylistDialog dialog{
        {},
        {},
        [database](const EngineKey&, const DynamicPlaylistDefinition& definition,
                   const core::CancellationToken& cancellation, DynamicPlaylistService::Progress,
                   const DynamicPlaylistService::Completion& completion) {
            const engine::LocalCatalogue catalogue{database};
            auto store = engine::Workspace::open(database);
            QVERIFY(store.has_value());
            engine::DynamicPicker picker{*store, catalogue, {}};
            auto picked = picker.pick(engine::dynamic_rule_from_json(dynamicRuleJson(definition)),
                                      cancellation);
            if (!picked) {
                completion(std::unexpected(picked.error()));
                return;
            }
            auto rows = cached_library_rows(catalogue, picked->paths, cancellation);
            if (!rows) {
                completion(std::unexpected(rows.error()));
                return;
            }
            completion(DynamicPlaylistService::Picked{
                .tracks = std::move(*rows), .matched = picked->matched, .unmatched = 0U});
        }};
    dialog.setAttribute(Qt::WA_DeleteOnClose, false);
    // The catalogue is an engine's, here one on this database.
    testing::TestEngine catalogues_engine;
    QVERIFY2(catalogues_engine.start(std::filesystem::path{database}.parent_path()),
             catalogues_engine.log().constData());
    CatalogueSource catalogues;
    LocalLibraryPanel panel(catalogues);
    connect(&panel, &LocalLibraryPanel::libraryContentChanged, &dialog,
            &DynamicPlaylistDialog::libraryChanged);
    dialog.show();
    auto* input = dialog.findChild<QLineEdit*>(QStringLiteral("dynamic-query"));
    auto* refresh = dialog.findChild<QPushButton*>(QStringLiteral("dynamic-refresh"));
    auto* view = dialog.findChild<QTableView*>(QStringLiteral("dynamic-tracks"));
    input->setText(QStringLiteral("title IS Alpha"));
    refresh->click();
    QCOMPARE(view->model()->rowCount(), 1);
    auto* model = qobject_cast<LocalListModel*>(view->model());
    QVERIFY(model);
    QCOMPARE(model->rows().front().raw_path, alpha);
    // Newly indexed matching tracks join the same definition after invalidation.
    QVERIFY(!fixture(root, "02.flac", "Alpha").empty());
    panel.findChild<QToolButton*>(QStringLiteral("local-library-scan"))->click();
    QTRY_COMPARE(view->model()->rowCount(), 2);
    // A committed index change uses the same invalidation without scanning files.
    QVERIFY(library->remove_root(root.native()));
    panel.refreshLibrary();
    QTRY_COMPARE(view->model()->rowCount(), 0);
    QVERIFY(library->add_root(root.native()));
    panel.findChild<QToolButton*>(QStringLiteral("local-library-scan"))->click();
    QTRY_COMPARE(view->model()->rowCount(), 2);
    // Results remain entirely index-backed when the media folder goes offline.
    std::filesystem::rename(root, base / "offline");
    refresh->click();
    QCOMPARE(view->model()->rowCount(), 2);
    std::vector<LocalTrackRow> snapshot;
    connect(&dialog, &DynamicPlaylistDialog::snapshotRequested, &dialog,
            [&snapshot](const QString&, const DynamicPlaylistService::Tracks& tracks) {
                snapshot = tracks;
            });
    dialog.findChild<QPushButton*>(QStringLiteral("dynamic-open"))->click();
    QCOMPARE(snapshot.size(), 2U);
    QVERIFY(snapshot.front().probed);
    auto cancelled = core::CancellationSource{};
    cancelled.request_cancellation();
    const engine::LocalCatalogue catalogue{database};
    QVERIFY(!cached_library_rows(catalogue, {alpha}, cancelled.token()));
}

void LocalLibraryTest::databaseSearchOpensCachedRowsWithoutFiles() {
    QTemporaryDir temporary;
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto alpha = fixture(root, "raw-\xff.flac", "Alpha");
    const auto beta = fixture(root, "02.flac", "Beta");
    const auto database = base / "lists.sqlite";
    auto library = persistence::LocalLibrary::open(database);
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress progress;
    QVERIFY(library->scan({}, progress));
    std::filesystem::rename(root, base / "offline");
    const auto cached = library->cached_tracks({beta, alpha, beta});
    QVERIFY(cached && cached->size() == 3);
    QCOMPARE(cached->at(0).raw_path, beta);
    QCOMPARE(cached->at(1).raw_path, alpha);
    QCOMPARE(cached->at(2).raw_path, beta);
    QCOMPARE(cached->at(1).facts.title, std::string{"Alpha"});
    QVERIFY(cached->at(1).facts.sample_rate > 0);
    QVERIFY(!library->cached_tracks({"/not-indexed.flac"}));
    // The technicals alone: indexed or read from the file, one for each path.
    const auto elsewhere = fixture(base / "elsewhere", "03.flac", "Gamma");
    const auto technicals = library->technicals({beta, "/not-there.flac", alpha, elsewhere, beta});
    QVERIFY(technicals && technicals->size() == 5);
    QVERIFY(!technicals->at(1));
    for (const auto at : {0U, 2U, 3U, 4U}) {
        QVERIFY(technicals->at(at));
        QCOMPARE(technicals->at(at)->codec, std::string{"flac"});
        QCOMPARE(technicals->at(at)->sample_rate,
                 static_cast<int>(cached->at(0).facts.sample_rate));
    }
    core::CancellationSource cancellation;
    cancellation.request_cancellation();
    const auto cancelled = library->cached_tracks({alpha}, cancellation.token());
    QVERIFY(!cancelled && cancelled.error().code == core::ErrorCode::cancelled);

    // The catalogue is an engine's, here one on this database.
    testing::TestEngine search_catalogues_engine;
    QVERIFY2(search_catalogues_engine.start(std::filesystem::path{database}.parent_path()),
             search_catalogues_engine.log().constData());
    CatalogueSource search_catalogues;
    PresetService presets{base / "presets.sqlite"};
    SearchDialog dialog{search_catalogues, presets, EngineKey::local(), {}};
    dialog.show();
    auto* input = dialog.findChild<QLineEdit*>(QStringLiteral("bench-search-input"));
    auto* mode = dialog.findChild<QCheckBox*>(QStringLiteral("bench-search-query-mode"));
    auto* results = dialog.findChild<QListWidget*>(QStringLiteral("bench-search-results"));
    auto* open = dialog.findChild<QPushButton*>(QStringLiteral("bench-search-open-tab"));
    QVERIFY(input && mode && results && open);
    QSignalSpy requested{&dialog, &SearchDialog::rowsRequested};
    mode->setChecked(true);
    input->setText(QStringLiteral("codec IS flac SORT DESCENDING BY %title%"));
    QTRY_COMPARE(results->count(), 2);
    // A query's matches are shown as lines; their rows are read when opened.
    open->click();
    QTRY_COMPARE(requested.size(), 1);
    const auto rows = requested.takeFirst().at(1).value<std::vector<LocalTrackRow>>();
    QCOMPARE(rows.size(), 2U);
    QCOMPARE(rows[0].raw_path, beta);
    QCOMPARE(rows[1].raw_path, alpha);
    QCOMPARE(rows[1].title, std::string{"Alpha"});
    QCOMPARE(rows[1].metadata.first_effective_value("albumartist"),
             std::optional<std::string>{"Björk"});
    QCOMPARE(rows[1].metadata.fields.front().provenance,
             metadata::FieldProvenance::cached_snapshot);
    QVERIFY(rows[1].probed && rows[1].technicals && rows[1].duration_ms);
    QVERIFY(rows[1].source_revision);
    mode->setChecked(false);
}

void LocalLibraryTest::queryModeFiltersAndCommitsResults() {
    QTemporaryDir temporary;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temporary.path());
    QCoreApplication::setOrganizationName(QStringLiteral("TrackknifeLibraryTests"));
    QCoreApplication::setApplicationName(QStringLiteral("LocalLibraryQuery"));
    QSettings{}.clear();
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto jazz = fixture(root, "01.flac", "Alpha");
    const auto rock = fixture(root, "02.flac", "Beta");
    QVERIFY(!jazz.empty() && !rock.empty());
    const auto tag_genre = [](const std::string& path, const char* genre) {
        TagLib::FLAC::File file{path.c_str()};
        auto properties = file.properties();
        properties.replace("GENRE", TagLib::String{genre});
        file.setProperties(properties);
        QVERIFY(file.save());
    };
    tag_genre(jazz, "Jazz");
    tag_genre(rock, "Rock");
    const auto database = base / "lists.sqlite";
    auto library = persistence::LocalLibrary::open(database);
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress progress;
    QVERIFY(library->scan({}, progress).has_value());
    QCOMPARE(progress.indexed.load(), 2U);

    // The catalogue is an engine's, here one on this database.
    testing::TestEngine catalogues_engine;
    QVERIFY2(catalogues_engine.start(std::filesystem::path{database}.parent_path()),
             catalogues_engine.log().constData());
    CatalogueSource catalogues;
    LocalLibraryPanel panel{catalogues};
    panel.show();
    auto* search = panel.findChild<QLineEdit*>(QStringLiteral("local-library-search"));
    auto* toggle = panel.findChild<QCheckBox*>(QStringLiteral("local-library-query-toggle"));
    auto* error = panel.findChild<QLabel*>(QStringLiteral("local-library-query-error"));
    auto* tree = panel.findChild<QTreeView*>();
    QVERIFY(search != nullptr && toggle != nullptr && error != nullptr && tree != nullptr);
    QVERIFY(!toggle->isChecked());
    toggle->setChecked(true);

    QSignalSpy committed{&panel, &LocalLibraryPanel::searchCommitted};
    search->setText(QStringLiteral("genre IS jazz"));
    auto* model = tree->model();
    QTRY_VERIFY(model->rowCount() == 1 &&
                model->data(model->index(0, 0)).toString() == QStringLiteral("Tracks"));
    const auto group = model->index(0, 0);
    QTRY_COMPARE(model->rowCount(group), 1);
    QVERIFY(model->data(model->index(0, 0, group)).toString().contains(QStringLiteral("Alpha")));
    QVERIFY(!error->isVisible());

    // Malformed structure is a visible diagnostic, not a word search.
    search->setText(QStringLiteral("genre HAS"));
    QTRY_VERIFY(error->isVisible());
    QVERIFY(!error->text().isEmpty());

    // A valid query commits its full filtered result set.
    search->setText(QStringLiteral("genre IS rock OR genre IS jazz"));
    QTRY_VERIFY(!error->isVisible());
    QTRY_VERIFY(model->rowCount() == 1 && model->rowCount(model->index(0, 0)) == 2);
    QTest::keyClick(search, Qt::Key_Return);
    QTRY_COMPARE(committed.size(), 1);
    const auto arguments = committed.takeFirst();
    QCOMPARE(arguments.at(0).toString(), QStringLiteral("genre IS rock OR genre IS jazz"));
    const auto rows = arguments.at(1).value<std::vector<LocalTrackRow>>();
    QCOMPARE(rows.size(), 2U);
    QVERIFY(rows.front().probed && rows.front().technicals.has_value());

    QSignalSpy failed{&panel.browser(), &LibraryBrowser::searchFailed};
    search->setText(QStringLiteral("genre IS classical"));
    panel.commitSearch();
    QTRY_COMPARE(failed.size(), 1);
    QCOMPARE(failed.takeFirst().front().toString(), search->text());
    QVERIFY(committed.isEmpty());

    // Off again: the plain word search is untouched and the sticky
    // setting resets for later tests.
    toggle->setChecked(false);
    search->setText(QStringLiteral("Alpha"));
    QTRY_VERIFY(model->rowCount() == 2);
    search->setText(QStringLiteral("missing title"));
    panel.commitSearch();
    QTRY_COMPARE(failed.size(), 1);
    QCOMPARE(failed.takeFirst().front().toString(), search->text());
    QVERIFY(committed.isEmpty());
    panel.stop();
}

void LocalLibraryTest::dragResolvesUnloadedPagesAndRawPaths() {
    QTemporaryDir temporary;
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto raw = fixture(root, "raw-\xff.flac");
    QVERIFY(!raw.empty());
    for (int index = 0; index < 204; ++index) {
        std::filesystem::copy_file(std::filesystem::path{raw},
                                   root / (std::to_string(index) + ".flac"));
    }
    auto library = persistence::LocalLibrary::open(base / "lists.sqlite");
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress progress;
    QVERIFY(library->scan({}, progress));
    // The catalogue is an engine's, here one on this database.
    testing::TestEngine catalogues_engine;
    QVERIFY2(catalogues_engine.start(std::filesystem::path{base / "lists.sqlite"}.parent_path()),
             catalogues_engine.log().constData());
    CatalogueSource catalogues;
    LocalLibraryPanel panel{catalogues};
    panel.resize(420, 400);
    panel.show();
    auto* tree = panel.findChild<QTreeView*>();
    QTRY_COMPARE(tree->model()->rowCount(), 1);
    const auto artist = tree->model()->index(0, 0);
    QVERIFY(!tree->isExpanded(artist));
    std::unique_ptr<QMimeData> mime{tree->model()->mimeData({artist})};
    const auto* files = dynamic_cast<ui::LocalFilesMimeData*>(mime.get());
    QVERIFY(files);
    std::vector<std::string> paths;
    files->resolve([&](std::vector<std::string> resolved) { paths = std::move(resolved); });
    QTRY_COMPARE(paths.size(), 205U);
    QVERIFY(std::ranges::find(paths, raw) != paths.end());
    QVERIFY(!tree->isExpanded(artist));
    QVERIFY(!panel.property("scanning").toBool());
    // Branch interaction and inline actions work with local presentation
    // data, without enabling actions on placeholder rows.
    tree->setCurrentIndex(artist);
    QTest::keyClick(tree, Qt::Key_Return);
    QTRY_VERIFY(tree->isExpanded(artist));
    QTRY_VERIFY(tree->model()
                    ->index(0, 0, artist)
                    .data()
                    .toString()
                    .contains(QStringLiteral("Test album")));
    const auto album = tree->model()->index(0, 0, artist);
    std::vector<persistence::LibraryEntry> selected;
    auto expected = LocalLibraryAction::append;
    connect(&panel, &LocalLibraryPanel::actionRequested, &panel,
            [&](std::vector<persistence::LibraryEntry> entries, LocalLibraryAction action) {
                QCOMPARE(action, expected);
                selected = std::move(entries);
            });
    auto* library_tree = dynamic_cast<ui::LibraryTreeView*>(tree);
    QVERIFY(library_tree);
    const auto action_rect = library_tree->actionRect(tree->visualRect(album), 0);
    QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, action_rect.center());
    QCOMPARE(selected.size(), 1U);
    QCOMPARE(selected.front().kind, persistence::LibraryEntryKind::album);
    QCOMPARE(selected.front().tracks, 205U);
    tree->selectionModel()->select(artist, QItemSelectionModel::Select | QItemSelectionModel::Rows);
    selected.clear();
    QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, action_rect.center());
    QCOMPARE(tree->selectionModel()->selectedRows().size(), 2);
    QCOMPARE(selected.size(), 1U);
    QCOMPARE(selected.front().kind, persistence::LibraryEntryKind::artist);
    // The buttons Settings has chosen, each doing what it says wherever it
    // stands, and a larger one filling no more than its row.
    {
        QSettings settings;
        for (const auto& button : library_buttons) {
            settings.setValue(QLatin1String(button.setting), false);
        }
        panel.applyAppearance();
        QVERIFY(library_tree->actions().empty());
        QVERIFY(!library_tree->actionsAvailable(album));
        expected = LocalLibraryAction::request_end;
        settings.setValue(QLatin1String(libraryButton(expected).setting), true);
        settings.setValue(QLatin1String(library_button_size_key), 20);
        panel.applyAppearance();
        QCOMPARE(library_tree->actions().size(), 1U);
        const auto row = tree->visualRect(album);
        const auto large = library_tree->actionRect(row, 0);
        QVERIFY(large.width() > action_rect.width());
        QVERIFY(row.contains(large));
        selected.clear();
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, large.center());
        QCOMPARE(selected.size(), 1U);
        for (const auto& button : library_buttons) {
            settings.remove(QLatin1String(button.setting));
        }
        settings.remove(QLatin1String(library_button_size_key));
        panel.applyAppearance();
    }
    std::filesystem::rename(root, base / "offline");
    persistence::LibraryScanProgress offline;
    QVERIFY(library->scan({}, offline));
    panel.refreshLibrary();
    QTRY_VERIFY(
        tree->model()->index(0, 0).data().toString().contains(QStringLiteral("unavailable")));
    auto* menu = libraryMenu(&panel, tree->model()->index(0, 0));
    QVERIFY(menu);
    for (int action = 0; action < 4; ++action) {
        auto* command =
            menu->findChild<QAction*>(QStringLiteral("action-local-library-%1").arg(action));
        QVERIFY(command && !command->isEnabled());
    }
    menu->close();
    std::filesystem::rename(base / "offline", root);
    std::filesystem::remove(std::filesystem::path{raw});
}

void LocalLibraryTest::trackNumbersAppearInTreeAndSearch() {
    QTemporaryDir temporary;
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto first = fixture(root, "first.flac", "First song", "Test album", "3/12");
    const auto last = fixture(root, "last.flac", "Last song", "Test album", "12");
    const auto unknown = fixture(root, "unknown.flac", "Unnumbered", "Test album", "");
    auto library = persistence::LocalLibrary::open(base / "state.sqlite");
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress progress;
    QVERIFY(library->scan({}, progress));
    auto query = tracks();
    query.raw_path = first;
    auto page = library->query(query);
    QVERIFY(page && page->entries.size() == 1U);
    QCOMPARE(page->entries.front().track_number, 3);
    QCOMPARE(page->entries.front().label, std::string{"03. First song"});
    query.raw_path = last;
    QCOMPARE(library->query(query)->entries.front().label, std::string{"12. Last song"});
    query.raw_path = unknown;
    QCOMPARE(library->query(query)->entries.front().label, std::string{"Unnumbered"});
    QCOMPARE(library->query(tracks("First"))->entries.front().label,
             std::string{"Björk — 03. First song"});
    QCOMPARE(library->query(tracks("Unnumbered"))->entries.front().label,
             std::string{"Björk — Unnumbered"});
}

void LocalLibraryTest::albumCoversLoadAndRefresh() {
    QTemporaryDir temporary;
    const std::filesystem::path base{temporary.path().toStdString()};
    const auto root = base / "music";
    const auto source = fixture(root, "raw-\xff.flac");
    QVERIFY(!source.empty());
    QImage cover{512, 256, QImage::Format_RGB32};
    cover.fill(Qt::blue);
    QByteArray bytes;
    QBuffer buffer{&bytes};
    QVERIFY(buffer.open(QIODevice::WriteOnly));
    QVERIFY(cover.save(&buffer, "PNG"));
    {
        TagLib::FLAC::File file{source.c_str()};
        auto* picture = new TagLib::FLAC::Picture;
        picture->setType(TagLib::FLAC::Picture::FrontCover);
        picture->setMimeType("image/png");
        picture->setWidth(cover.width());
        picture->setHeight(cover.height());
        picture->setColorDepth(24);
        picture->setData(
            TagLib::ByteVector{bytes.constData(), static_cast<unsigned int>(bytes.size())});
        file.addPicture(picture);
        QVERIFY(file.save());
    }
    const auto folder_cover = QString::fromStdString((root / "cover.png").native());
    cover.fill(Qt::red);
    QVERIFY(cover.save(folder_cover));
    auto library = persistence::LocalLibrary::open(base / "lists.sqlite");
    QVERIFY(library && library->add_root(root.native()));
    persistence::LibraryScanProgress progress;
    QVERIFY(library->scan({}, progress));
    persistence::LibraryQuery albums;
    albums.kind = persistence::LibraryEntryKind::album;
    const auto album_key = library->query(albums)->entries.front().key;
    const auto representative = library->artwork_source(album_key);
    QVERIFY(representative && representative->has_value());
    QCOMPARE(**representative, source);
    // The catalogue is an engine's, here one on this database.
    testing::TestEngine catalogues_engine;
    QVERIFY2(catalogues_engine.start(std::filesystem::path{base / "lists.sqlite"}.parent_path()),
             catalogues_engine.log().constData());
    CatalogueSource catalogues;
    LocalLibraryPanel panel{catalogues};
    panel.resize(420, 400);
    auto* tree = panel.findChild<QTreeView*>();
    auto* search = panel.findChild<QLineEdit*>();
    search->setText(QStringLiteral("Test album"));
    panel.show();
    const auto album = [&] { return tree->model()->index(0, 0, tree->model()->index(0, 0)); };
    const auto image = [&] {
        return album().data(Qt::DecorationRole).value<QIcon>().pixmap(128, 128).toImage();
    };
    const auto color = [&] {
        const auto loaded = image();
        return loaded.isNull() ? QColor{}
                               : loaded.pixelColor(loaded.width() / 2, loaded.height() / 2);
    };
    QTRY_COMPARE(color(), QColor{Qt::blue});
    QVERIFY(!panel.property("scanning").toBool());
    {
        TagLib::FLAC::File file{source.c_str()};
        file.removePictures();
        QVERIFY(file.save());
    }
    // Operation notifications invalidate thumbnails without a library scan.
    panel.refreshLibrary();
    QTRY_COMPARE(color(), QColor{Qt::red});
    QVERIFY(!panel.property("scanning").toBool());
    cover.fill(Qt::green);
    QVERIFY(cover.save(folder_cover));
    QCOMPARE(color(), QColor{Qt::red});
    panel.findChild<QToolButton*>(QStringLiteral("local-library-scan"))->click();
    QTRY_COMPARE(color(), QColor{Qt::green});
    QTRY_VERIFY(!panel.property("scanning").toBool());
    core::CancellationSource cancelled;
    cancelled.request_cancellation();
    QVERIFY(ui::artworkThumbnail(formats::load_track_artwork(source, cancelled.token())).isNull());
    // Corrupt and oversized fallback images leave the placeholder intact.
    {
        std::ofstream invalid{root / "cover.png", std::ios::binary | std::ios::trunc};
        invalid << "not an image";
    }
    QVERIFY(ui::artworkThumbnail(formats::load_track_artwork(source)).isNull());
    std::filesystem::resize_file(root / "cover.png", 17U * 1024U * 1024U);
    QVERIFY(ui::artworkThumbnail(formats::load_track_artwork(source)).isNull());
    panel.stop();
    QVERIFY(std::filesystem::remove(std::filesystem::path{source}));
}

} // namespace trackknife::bench

QTEST_MAIN(trackknife::bench::LocalLibraryTest)
#include "local_library_test.moc"
