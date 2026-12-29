// SPDX-License-Identifier: GPL-3.0-only

// The window test: searching: the search dialog, quick find and the command palette.

#include "window_test.hpp"

#include "trackknife/engine/remote_catalogue.hpp"
#include "trackknife/persistence/local_library.hpp"
#include "workspace/quick_pick_session.hpp"

#include <QSemaphore>

namespace trackknife::bench {

class BenchMainWindowTest::Search final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void quickAlbumFindsByWords();
    void closeDuringLibrarySearch();
    void closeDuringTabSearch();
    void replacedSearchUsesOneSnapshotAndOpensEveryMatch();
    void commandPaletteTracksAvailabilityAndLifetime();
    void commandPaletteHidesWhatAGreyedMenuHolds();
    void searchDialogSearchesTheTabsRows();
    void savedSearchesSurviveTheDialogAndRejectStaleEdits();
    void presetsReportOpenFailureToQueuedRequests();
    void resultsOpenInTheirLayout();
};

namespace {

// Hold a real catalogue's first connection until the window has gone away.
// The timeout only keeps a regression from hanging the suite.
struct DelayedConnection {
    QSemaphore started;
    QSemaphore resume;
    QSemaphore resumed;
};

auto delayedCatalogue(const std::shared_ptr<DelayedConnection>& delay) {
    return std::make_shared<engine::RemoteCatalogue>(
        [delay]() -> engine::RemoteCatalogue::Connection {
            delay->started.release();
            if (delay->resume.tryAcquire(1, 5000)) {
                delay->resumed.release();
            }
            return core::fail(core::ErrorCode::backend, "old search");
        });
}

} // namespace

void BenchMainWindowTest::Search::closeDuringLibrarySearch() {
    auto delay = std::make_shared<DelayedConnection>();
    {
        QuickPickSession picker{QuickPickKind::track, delayedCatalogue(delay), {}};
        picker.search();
        QTRY_VERIFY(delay->started.available() > 0);
    }
    delay->resume.release();
    QTRY_VERIFY(delay->resumed.available() > 0);
}

void BenchMainWindowTest::Search::closeDuringTabSearch() {
    QTemporaryDir directory;
    CatalogueSource catalogue;
    PresetService presets{directory.filePath(QStringLiteral("presets.sqlite")).toStdString()};
    auto delay = std::make_shared<DelayedConnection>();
    {
        SearchSession session{catalogue, presets, EngineKey::local(), [&] {
                                  return SearchSession::TabSnapshot{{},
                                                                    {LocalTrackRow{}},
                                                                    EngineKey::local(),
                                                                    delayedCatalogue(delay)};
                              }};
        session.setScope(1);
        session.setQueryMode(true);
        session.setText(QStringLiteral("HISTORY(playcount) EQUAL 0"));
        QTRY_VERIFY(delay->started.available() > 0);
    }
    delay->resume.release();
    QTRY_VERIFY(delay->resumed.available() > 0);
}

void BenchMainWindowTest::Search::replacedSearchUsesOneSnapshotAndOpensEveryMatch() {
    QTemporaryDir directory;
    CatalogueSource catalogue;
    PresetService presets{directory.filePath(QStringLiteral("presets.sqlite")).toStdString()};
    const auto engine = EngineKey::fromText(QStringLiteral("other"));
    auto delay = std::make_shared<DelayedConnection>();
    int snapshots = 0;
    SearchSession session{catalogue, presets, EngineKey::local(), [&] {
                              ++snapshots;
                              SearchSession::TabSnapshot tab{
                                  {}, {LocalTrackRow{}}, engine, delayedCatalogue(delay)};
                              if (snapshots == 2) {
                                  tab.rows.resize(20'001);
                                  tab.rows.front().title = "First";
                                  tab.rows.back().title = "Last";
                              } else if (snapshots == 3) {
                                  tab.rows.resize(2);
                                  tab.rows.front().title = "Zebra";
                                  tab.rows.back().title = "Ant";
                              }
                              return tab;
                          }};
    session.setScope(1);
    session.setQueryMode(true);
    session.setText(QStringLiteral("HISTORY(playcount) EQUAL 0"));
    QTRY_VERIFY(delay->started.available() > 0);
    QCOMPARE(snapshots, 1);
    session.setText(QStringLiteral("ALL"));
    delay->resume.release();
    QTRY_VERIFY(session.canOpen());
    QCOMPARE(snapshots, 2);
    QCOMPARE(session.results().size(), 20'000U);
    QVERIFY(session.results().front().label.endsWith(QStringLiteral("First")));
    bool opened = false;
    connect(&session, &SearchSession::rowsRequested, this,
            [&](const QString&, const std::vector<LocalTrackRow>& rows, LocalLibraryAction,
                const EngineKey& source) {
                QCOMPARE(source, engine);
                QCOMPARE(rows.size(), 20'001U);
                QCOMPARE(rows.back().title, std::string{"Last"});
                opened = true;
            });
    session.openAll(LocalLibraryAction::append);
    QVERIFY(opened);

    session.setText(QStringLiteral("ALL SORT BY %title%"));
    QTRY_COMPARE(session.results().size(), 2U);
    QVERIFY(session.results().front().label.endsWith(QStringLiteral("Ant")));
    QCOMPARE(snapshots, 3);
}

void BenchMainWindowTest::Search::savedSearchesSurviveTheDialogAndRejectStaleEdits() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("new/presets.sqlite")).toStdString();
    CatalogueSource catalogue;
    {
        PresetService presets{path};
        {
            SearchSession first{catalogue, presets, EngineKey::local(), {}};
            QTRY_VERIFY(first.savedAvailable());
            first.setText(QStringLiteral("album"));
            first.setListView(QStringLiteral("plain-columns"));
            first.saveAs(QStringLiteral("Albums"));
            // Close before the worker replies. The queued save must still run.
        }
        SearchSession editor{catalogue, presets, EngineKey::local(), {}};
        SearchSession stale{catalogue, presets, EngineKey::local(), {}};
        QTRY_VERIFY(editor.savedAvailable() && stale.savedAvailable());
        QCOMPARE(editor.savedNames().last(), QStringLiteral("Albums"));
        editor.selectSaved(1);
        stale.selectSaved(1);
        editor.rename(QStringLiteral("My albums"));
        QTRY_COMPARE(editor.selectedName(), QStringLiteral("My albums"));
        // The layout is saved with it, and another is a change to save.
        editor.useSaved(1);
        QCOMPARE(editor.listView(), QStringLiteral("plain-columns"));
        QVERIFY(!editor.canUpdate());
        editor.setListView(QStringLiteral("codecs"));
        QVERIFY(editor.canUpdate());
        editor.update();
        QTRY_VERIFY(editor.savedAvailable());
        QVERIFY(!editor.canUpdate());
        stale.remove();
        QTRY_VERIFY(stale.savedStatus().contains(QStringLiteral("changed or was deleted")));
    }
    PresetService reopened{path};
    SearchSession current{catalogue, reopened, EngineKey::local(), {}};
    QTRY_VERIFY(current.savedAvailable());
    QCOMPARE(current.savedNames().last(), QStringLiteral("My albums"));
    current.useSaved(1);
    QCOMPARE(current.listView(), QStringLiteral("codecs"));
    current.remove();
    QTRY_COMPARE(current.savedNames().size(), 1);
}

void BenchMainWindowTest::Search::presetsReportOpenFailureToQueuedRequests() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    // SQLite cannot open the directory itself as a file.
    QString opening;
    QString loading;
    QString removing;
    const auto path = directory.filePath(QStringLiteral("presets.sqlite"));
    QVERIFY(QDir{}.mkdir(path));
    PresetService presets{path.toStdString(), nullptr, [&](QString error) { opening = error; }};
    presets.loadEncoderPresets([&](const auto& items, QString error) {
        QVERIFY(items.empty());
        loading = error;
    });
    presets.removeEncoderPreset(core::StableId::random(), [&](QString error) { removing = error; });
    QTRY_VERIFY(!opening.isEmpty() && !loading.isEmpty() && !removing.isEmpty());
    QCOMPARE(loading, opening);
    QCOMPARE(removing, opening);

    QVERIFY(QDir{}.rmdir(path));
    CatalogueSource catalogue;
    SearchSession retry{catalogue, presets, EngineKey::local(), {}};
    QTRY_VERIFY(retry.savedAvailable());
}

// A preset's layout is a shipped one, is shown to be changed, and draws the new
// tab; the tab searched keeps its own.
void BenchMainWindowTest::Search::resultsOpenInTheirLayout() {
    for (const auto& preset : query::search_presets()) {
        QVERIFY(preset.list_view.empty() || lists::shipped_list_view(preset.list_view) != nullptr);
    }
    // One of the user's own by the same name is another view.
    auto mine = *lists::shipped_list_view(lists::codecs_view_id);
    mine.id = "view-mine";
    mine.builtin = false;
    QVERIFY(saveCustomListViews({mine}).has_value());
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    auto* searched = window.currentListTab();
    QVERIFY(searched != nullptr);
    const auto before = searched->view_layout.view;
    std::vector<LocalTrackRow> rows(2);
    rows[0].raw_path = "/music/one.mp3";
    rows[0].title = "One";
    rows[0].technicals = LocalTrackTechnicals{.codec = "mp3"};
    rows[1].raw_path = "/music/two.flac";
    rows[1].title = "Two";
    rows[1].technicals = LocalTrackTechnicals{.codec = "flac"};
    rows[0].probed = rows[1].probed = true;
    searched->model->replaceRows(rows, true);

    window.openSearchDialog();
    auto* dialog = window.findChild<SearchDialog*>(QStringLiteral("bench-search-dialog"));
    QVERIFY(dialog != nullptr);
    auto* layout = dialog->findChild<QComboBox*>(QStringLiteral("bench-search-list-view"));
    auto* open = dialog->findChild<QPushButton*>(QStringLiteral("bench-search-open-tab"));
    auto* presets = dialog->findChild<QMenu*>(QStringLiteral("bench-search-presets-menu"));
    QVERIFY(layout && open && presets);
    QCOMPARE(layout->currentIndex(), 0);
    emit presets->aboutToShow();
    // In the library, every preset about codecs; and one that is not goes back.
    for (const auto* codecs : {"lossy", "lossless", "by-codec"}) {
        dialog->findChild<QAction*>(QStringLiteral("search-preset-%1").arg(QLatin1String(codecs)))
            ->trigger();
        QCOMPARE(layout->currentData().toString(), QStringLiteral("codecs"));
        dialog->findChild<QAction*>(QStringLiteral("search-preset-unrated-tracks"))->trigger();
        QCOMPARE(layout->currentIndex(), 0);
    }
    dialog->findChild<QComboBox*>(QStringLiteral("bench-search-scope"))->setCurrentIndex(1);
    dialog->findChild<QAction*>(QStringLiteral("search-preset-by-codec"))->trigger();
    QCOMPARE(layout->currentData().toString(), QStringLiteral("codecs"));
    QTRY_VERIFY(open->isEnabled());
    open->click();
    auto* opened = window.currentListTab();
    QVERIFY(opened != searched);
    QCOMPARE(opened->view_layout.view, QStringLiteral("codecs"));
    QCOMPARE(QString::fromStdString(opened->document.name),
             QStringLiteral("Search: Everything, sorted by codec"));
    QCOMPARE(opened->model->rowCount(), 2);
    QCOMPARE(opened->model->rows().front().title, std::string{"Two"});
    QCOMPARE(searched->view_layout.view, before);
}

void BenchMainWindowTest::Search::quickAlbumFindsByWords() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto music = media.filePath(QStringLiteral("music"));
    QVERIFY(QDir{}.mkpath(music));
    QVERIFY(materialize_audio_fixture(QStringLiteral("art-tone-flac.b64"),
                                      music + QStringLiteral("/art.flac")));
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    persistence::LibraryEntry album;
    {
        auto catalogue = window.localCatalogue()->open();
        QVERIFY(catalogue->add_root(QFile::encodeName(music).toStdString()).has_value());
        persistence::LibraryScanProgress progress;
        QVERIFY(catalogue->scan({}, progress).has_value());
        persistence::LibraryQuery albums;
        albums.kind = persistence::LibraryEntryKind::album;
        const auto page = catalogue->query(albums);
        QVERIFY(page && page->entries.size() == 1U && !page->entries.front().date.empty());
        album = page->entries.front();
    }
    auto* tab = window.currentListTab();
    QVERIFY(tab != nullptr && EngineKey::of(tab->document).isLocal());
    tab->model->replaceRows({}, true);

    window.findChild<QAction*>(QStringLiteral("action-quick-album"))->trigger();
    QuickPickPopup* popup = nullptr;
    for (auto* candidate : window.findChildren<QuickPickPopup*>()) {
        if (candidate->isVisible()) {
            popup = candidate;
        }
    }
    QVERIFY(popup != nullptr);
    // A word of the album and its year, in any case.
    QTest::keyClicks(popup->input(),
                     QString::fromStdString(album.album).section(QLatin1Char(' '), 0, 0).toUpper() +
                         QStringLiteral(" ") + QString::fromStdString(album.date));
    QTRY_COMPARE(popup->results()->count(), 1);
    // Enter: added to the list in front.
    QTest::keyClick(popup->input(), Qt::Key_Return);
    QTRY_COMPARE(tab->model->rowCount(), 1);
}

void BenchMainWindowTest::Search::commandPaletteTracksAvailabilityAndLifetime() {
    QAction first{QStringLiteral("Open files")};
    first.setObjectName(QStringLiteral("action-open-files"));
    auto second = std::make_unique<QAction>(QStringLiteral("Open folder"));
    second->setObjectName(QStringLiteral("action-open-folder"));
    second->setEnabled(false);
    QSignalSpy triggered{&first, &QAction::triggered};
    ui::CommandPalette palette({&first, &first, second.get()});
    palette.show();
    auto* filter = palette.findChild<QLineEdit*>(QStringLiteral("command-filter"));
    auto* results = palette.findChild<QListWidget*>(QStringLiteral("command-results"));
    auto* run = palette.findChild<QPushButton*>(QStringLiteral("command-run"));
    QCOMPARE(results->count(), 1);
    second->setEnabled(true);
    QCOMPARE(results->count(), 2);
    QTest::keyClick(filter, Qt::Key_Down);
    QCOMPARE(results->currentRow(), 1);
    QVERIFY(run->isEnabled());
    second->setEnabled(false);
    QCOMPARE(results->count(), 1);
    QCOMPARE(results->currentRow(), 0);
    second->setEnabled(true);
    QCOMPARE(results->count(), 2);
    second.reset();
    QCOMPARE(results->count(), 1);
    filter->setText(QStringLiteral("files open"));
    QCOMPARE(results->count(), 1);
    first.setEnabled(false);
    QCOMPARE(results->count(), 0);
    QVERIFY(!run->isEnabled());
    QTest::keyClick(filter, Qt::Key_Return);
    QCOMPARE(triggered.count(), 0);
    first.setEnabled(true);
    QCOMPARE(results->count(), 1);
    first.setVisible(false);
    QCOMPARE(results->count(), 0);
    QVERIFY(!run->isEnabled());
    first.setVisible(true);
    QTest::keyClick(filter, Qt::Key_Return);
    QCOMPARE(triggered.count(), 1);
    QVERIFY(!palette.isVisible());
}

void BenchMainWindowTest::Search::commandPaletteHidesWhatAGreyedMenuHolds() {
    QMainWindow window;
    auto* menu = window.menuBar()->addMenu(QStringLiteral("&Edit"));
    auto* sort = menu->addMenu(QStringLiteral("Sort list"));
    auto* by_artist = sort->addAction(QStringLiteral("By artist"));
    menu->addSeparator();
    auto* heading = new QWidgetAction(menu);
    heading->setDefaultWidget(new QLabel(QStringLiteral("Heading")));
    menu->addAction(heading);
    auto* key_only = new QAction(QStringLiteral("Focus search"), &window);
    window.addAction(key_only);
    QSignalSpy triggered{by_artist, &QAction::triggered};

    const auto commands = ui::windowCommands(window);
    QCOMPARE(commands.size(), 2);
    QCOMPARE(commands.front().action.data(), by_artist);
    QCOMPARE(commands.front().path,
             (QStringList{QStringLiteral("Edit"), QStringLiteral("Sort list")}));
    QCOMPARE(commands.back().action.data(), key_only);

    ui::CommandPalette palette(commands);
    palette.show();
    auto* filter = palette.findChild<QLineEdit*>(QStringLiteral("command-filter"));
    auto* results = palette.findChild<QListWidget*>(QStringLiteral("command-results"));
    filter->setText(QStringLiteral("sort"));
    QCOMPARE(results->count(), 1);
    QCOMPARE(results->item(0)->text(), QStringLiteral("Sort list › By artist"));
    sort->setEnabled(false);
    QCOMPARE(results->count(), 0);
    sort->setEnabled(true);
    QCOMPARE(results->count(), 1);
    QTest::keyClick(filter, Qt::Key_Return);
    QCOMPARE(triggered.count(), 1);
}

void BenchMainWindowTest::Search::searchDialogSearchesTheTabsRows() {
    // A tab's rows come filled by their engine, technicals and
    // all, so a technical query reads them as they are -- nothing probed.
    LocalTrackRow row;
    row.raw_path = "/music/tone.flac";
    row.title = "Restored";
    row.metadata.fields.push_back({.canonical_name = "title",
                                   .native_name = "TITLE",
                                   .values = {"Restored"},
                                   .qualifier = {},
                                   .provenance = metadata::FieldProvenance::embedded});
    row.technicals =
        LocalTrackTechnicals{.codec = "flac", .sample_rate = 44'100, .bits = 16, .channels = 2};
    row.probed = true;

    CatalogueSource catalogues;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    PresetService presets{directory.filePath(QStringLiteral("presets.sqlite")).toStdString()};
    SearchDialog dialog{catalogues, presets, EngineKey::local(),
                        [&row]() -> std::optional<SearchDialog::TabSnapshot> {
                            return SearchDialog::TabSnapshot{
                                QStringLiteral("Fixture"), {row}, EngineKey::local(), {}};
                        }};
    dialog.show();
    auto* scope = dialog.findChild<QComboBox*>(QStringLiteral("bench-search-scope"));
    auto* input = dialog.findChild<QLineEdit*>(QStringLiteral("bench-search-input"));
    auto* mode = dialog.findChild<QCheckBox*>(QStringLiteral("bench-search-query-mode"));
    auto* results = dialog.findChild<QListWidget*>(QStringLiteral("bench-search-results"));
    QVERIFY(scope && input && mode && results);
    scope->setCurrentIndex(1);
    mode->setChecked(true);
    input->setText(QStringLiteral("samplerate GREATER 8000"));
    QTRY_COMPARE_WITH_TIMEOUT(results->count(), 1, 15'000);
    input->setText(QStringLiteral("samplerate GREATER 48000"));
    QTRY_COMPARE(results->count(), 0);
    input->setText(QStringLiteral("title HAS restored"));
    QTRY_COMPARE(results->count(), 1);

    // Tab rows expose their loaded content-identity ratings to
    // rating predicates without touching the library store.
    input->setText(QStringLiteral("rating GREATER 7"));
    QTRY_COMPARE(results->count(), 0);
    row.rating = 8U;
    row.album_rating = 6U;
    input->setText(QStringLiteral("rating GREATER 7 AND albumrating EQUAL 6"));
    QTRY_COMPARE(results->count(), 1);
    input->setText(QStringLiteral("rating MISSING"));
    QTRY_COMPARE(results->count(), 0);
    mode->setChecked(false);
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::Search)

#include "window_search_test.moc"
