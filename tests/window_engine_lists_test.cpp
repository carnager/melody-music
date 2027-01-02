// SPDX-License-Identifier: GPL-3.0-only

// The window test: lists kept on the engine and changed by other clients.

#include "bench/engine_list_sync.hpp"
#include "trackknife/engine/catalogue.hpp"
#include "window_test.hpp"
#include "workspace/file_opening.hpp"

#include "bench/file_scope_view.hpp"
#include "trackknife/core/engine_state.hpp"
#include "trackknife/engine/playback_methods.hpp"
#include "uicommon/library_tree_view.hpp"
#include "uicommon/track_row_roles.hpp"
#include "workspace/artwork_session.hpp"
#include "workspace/sources.hpp"

#include <QJsonArray>
#include <QJsonObject>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QStandardItemModel>
#include <sqlite3.h>

namespace trackknife::bench {

class BenchMainWindowTest::EngineLists final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void theWindowsListsAreOnItsEngine();
    void listsTravelAsEdits();
    void anotherClientsListChangesReachTheWindow();
    void filesRenamedUnderATabAskNothing();
    void aListChangedWhileClosedIsTakenUpOnOpening();
    void aPlaylistOpensAsATab();
    void aTabChangesItsPlaylistOnlyWhenSaved();
    void savingAsksBeforeItOverwritesWhatItDidNotRead();
    void anotherWindowsTabIsOnlyClosedHere();
    void tabsThatWerePlaylistsAreParted();
    void aListFromTheEngineCarriesItsLibraryTags();
    void aMoveIsFollowedInListsNotOpenHere();
    void aTabFollowsWhatOthersDoAndIsGoneWhenClosed();
    void closingWhatPlaysAsksAndStops();
    void aPlayingTabsEditsReachTheQueueAsEdits();
    void aListDeletedElsewhereWhileBeingWrittenStaysDeleted();
    void upNextFromAnotherClientShows();
    void tracksOfTheQueueAreLinked();
    void aSaveWritesOnlyListsThatChanged();
};

namespace {

// What another client does to a tab's list: its rows replaced, and its name.
bool rewritten(protocol::Client& client, const std::string& id, const std::string& name,
               const std::vector<std::string>& paths) {
    const auto list = client.call("list.get", protocol::Json{{"id", id}});
    if (!list) {
        return false;
    }
    auto gone = protocol::Json::array();
    for (const auto& item : list->at("items")) {
        gone.push_back(item.at("entry"));
    }
    auto items = listItems(paths);
    for (auto& item : items) {
        item["entry"] = core::StableId::random().to_string();
    }
    return client
        .call("list.edit",
              protocol::Json{{"id", id},
                             {"revision", list->at("revision")},
                             {"name", name},
                             {"edits", protocol::Json::array(
                                           {{{"remove", std::move(gone)}},
                                            {{"insert", std::move(items)}, {"after", nullptr}}})}})
        .has_value();
}

} // namespace

// Up Next is the engine's. What another client -- melody-cli, a
// rofi script, the phone -- asks for shows in the window's Up Next, and
// what it clears goes from it.
void BenchMainWindowTest::EngineLists::upNextFromAnotherClientShows() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto path = media.filePath(QStringLiteral("asked.wav"));
    write_wave(path, wave_sample_rate / 10U);
    const auto raw = QFile::encodeName(path).toStdString();
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY_WITH_TIMEOUT(window.localEngine().does_file_work, 10'000);
    auto client = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(client.has_value());
    // As melody-cli queues: the entry handed over, then asked for.
    const auto entry = core::StableId::random().to_string();
    QVERIFY((*client)
                ->call("playback.enqueue",
                       protocol::Json{{"entries", protocol::Json::array({protocol::Json{
                                                      {"entry", entry},
                                                      {"path", protocol::encode_raw_path(raw)},
                                                      {"title", "Asked elsewhere"},
                                                      {"group",
                                                       {{"album_artist", "Someone"},
                                                        {"artist", "Someone"},
                                                        {"album", "Elsewhere"},
                                                        {"date", "2026"}}}}})}})
                .has_value());
    QVERIFY((*client)
                ->call("playback.set_requests",
                       protocol::Json{{"entries", protocol::Json::array({entry})}})
                .has_value());
    QTRY_COMPARE_WITH_TIMEOUT(window.workspace_->playback_.requests.pending().size(), 1U, 10'000);
    const auto& shown = window.workspace_->playback_.requests.pending().front().source;
    QCOMPARE(shown.title, std::string{"Asked elsewhere"});
    QCOMPARE(shown.album, std::string{"Elsewhere"});
    QCOMPARE(shown.raw_path, raw);
    QCOMPARE(shown.entry_id.to_string(), entry);
    // Two requests can name the same file. Keep the local description
    // with its occurrence when another client puts a new one first.
    auto& requests = window.workspace_->playback_.requests;
    requests.updateSources([](LocalTrackRow& row) { row.title = "Known here"; });
    const auto other = core::StableId::random().to_string();
    const protocol::Json incoming{
        {"entry", other}, {"path", protocol::encode_raw_path(raw)}, {"title", "New request"}};
    QVERIFY((*client)
                ->call("playback.enqueue",
                       protocol::Json{{"entries", protocol::Json::array({incoming})}})
                .has_value());
    QVERIFY((*client)
                ->call("playback.set_requests",
                       protocol::Json{{"entries", protocol::Json::array({other, entry})}})
                .has_value());
    QTRY_COMPARE_WITH_TIMEOUT(requests.pending().size(), 2U, 10'000);
    QCOMPARE(requests.pending()[0].source.title, std::string{"New request"});
    QCOMPARE(requests.pending()[1].source.title, std::string{"Known here"});
    QVERIFY(!requests.canUndo());
    // Cleared elsewhere: gone here too.
    QVERIFY((*client)->call("playback.clear_requests").has_value());
    QTRY_VERIFY_WITH_TIMEOUT(window.workspace_->playback_.requests.pending().empty(), 10'000);
}

// A tab's list is on its engine: written with the tab's own id, updated as it
// changes, and gone from there when the tab closes.
void BenchMainWindowTest::EngineLists::theWindowsListsAreOnItsEngine() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.localPlayback() != nullptr && window.localPlayback()->active());
    auto engine = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(engine.has_value());
    const auto listed = [&engine](const std::string& id) -> std::optional<protocol::Json> {
        auto all = (*engine)->call("list.all");
        if (!all) {
            return std::nullopt;
        }
        for (const auto& list : all->value("lists", protocol::Json::array())) {
            if (list.value("id", std::string{}) == id) {
                return std::optional<protocol::Json>{std::in_place, list};
            }
        }
        return std::nullopt;
    };
    const auto rows = [](const int count) {
        std::vector<LocalTrackRow> made;
        for (int index = 0; index < count; ++index) {
            LocalTrackRow row;
            row.raw_path = "/music/list/" + std::to_string(index) + ".flac";
            row.title = "Track " + std::to_string(index);
            made.push_back(std::move(row));
        }
        return made;
    };

    auto* tab = window.workspace_->addList(persistence::ListDocument{.id = core::StableId::random(),
                                                                     .name = "Party",
                                                                     .pinned = false,
                                                                     .dirty = false,
                                                                     .items = {}},
                                           true);
    const auto id = tab->document.id.to_string();
    tab->model->appendRows(rows(3));
    window.workspace_->markTabDirty(*tab);

    // A working list of the tab's own id, with its entries.
    window.workspace_->persistNow(false);
    QTRY_VERIFY(listed(id).has_value() && listed(id)->value("tracks", 0) == 3);
    QCOMPARE(listed(id)->value("name", std::string{}), std::string{"Party"});
    QCOMPARE(listed(id)->value("kind", std::string{}), std::string{"working"});
    auto items = (*engine)->call("list.get", protocol::Json{{"id", id}});
    QVERIFY(items.has_value());
    QCOMPARE(items->at("items").at(1).value("title", std::string{}), std::string{"Track 1"});
    QCOMPARE(items->at("items").at(0).value("entry", std::string{}),
             tab->model->rows().front().entry_id.to_string());

    // Its edits too.
    tab->model->appendRows(rows(1));
    tab->document.dirty = true;
    window.workspace_->persistNow(false);
    QTRY_VERIFY(!window.workspace_->list_sync_->busy());
    QCOMPARE(listed(id)->value("tracks", 0), 4);

    // Closed, it is gone from the engine as well.
    window.closeTabAt(window.tabs_->indexOf(tab->view));
    QVERIFY(window.workspace_->tabForDocument(QString::fromStdString(id)) == nullptr);
    QTRY_VERIFY(!listed(id).has_value());
    (*engine)->close();
}

// A list is sent whole once, in batches the engine takes, and
// then as edits; a reconnect sends nothing; playing names the list; a long
// tab that is no playlist plays, its queue sent in parts.
void BenchMainWindowTest::EngineLists::listsTravelAsEdits() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.localPlayback() != nullptr && window.localPlayback()->active());
    auto engine = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(engine.has_value());
    const auto summary = [&engine](const std::string& id) -> protocol::Json {
        auto all = (*engine)->call("list.all");
        for (const auto& list :
             all ? all->value("lists", protocol::Json::array()) : protocol::Json::array()) {
            if (list.value("id", std::string{}) == id) {
                return list;
            }
        }
        return protocol::Json::object();
    };
    const auto entries = [&engine](const std::string& id) {
        std::vector<std::string> found;
        auto got = (*engine)->call("list.get", protocol::Json{{"id", id}});
        for (const auto& item :
             got ? got->value("items", protocol::Json::array()) : protocol::Json::array()) {
            found.push_back(item.value("entry", std::string{}));
        }
        return found;
    };
    const auto shown = [](const LocalListModel& model) {
        std::vector<std::string> found;
        for (const auto& row : model.rows()) {
            found.push_back(row.entry_id.to_string());
        }
        return found;
    };

    // 8,000 tracks, over two megabytes of list: more than the engine takes
    // in one line, so it arrives in batches.
    auto* tab = window.workspace_->addList(persistence::ListDocument{.id = core::StableId::random(),
                                                                     .name = "Long",
                                                                     .pinned = false,
                                                                     .dirty = false,
                                                                     .items = {}},
                                           true);
    const auto id = tab->document.id.to_string();
    std::vector<LocalTrackRow> made;
    for (int index = 0; index < 8'000; ++index) {
        LocalTrackRow row;
        row.raw_path = "/music/a rather long folder name/an album of some length/" +
                       std::to_string(index) + " - a title of usual length.flac";
        row.title = "A title of usual length " + std::to_string(index);
        row.artist = "Someone";
        row.album = "An album of some length";
        row.album_artist = "Someone";
        row.date = "1999";
        row.duration_ms = 200'000;
        made.push_back(std::move(row));
    }
    tab->model->appendRows(std::move(made));
    window.workspace_->markTabDirty(*tab);
    // Saved.
    tab->document.dirty = false;
    window.workspace_->persistNow(false);
    QTRY_VERIFY_WITH_TIMEOUT(
        summary(id).value("tracks", 0) == 8'000 && !window.workspace_->list_sync_->busy(), 30'000);
    QCOMPARE(entries(id), shown(*tab->model));
    const auto made_at = summary(id).value("revision", std::uint64_t{0});

    // Three rows dragged and saved: one edit, the list as shown.
    auto rows = tab->model->rows();
    std::rotate(rows.begin() + 5, rows.begin() + 8, rows.begin() + 101);
    tab->model->replaceRows(std::move(rows));
    window.workspace_->markTabDirty(*tab);
    tab->document.dirty = false;
    window.workspace_->persistNow(false);
    QTRY_VERIFY(summary(id).value("revision", std::uint64_t{0}) == made_at + 1U &&
                !window.workspace_->list_sync_->busy());
    QCOMPARE(entries(id), shown(*tab->model));

    // Reconnecting compares; nothing is written.
    window.workspace_->list_sync_->reconnected(window.localPlayback());
    window.workspace_->persistNow(false);
    QTRY_VERIFY(!window.workspace_->list_sync_->busy());
    QCOMPARE(summary(id).value("revision", std::uint64_t{0}), made_at + 1U);

    // Playing names the list: the engine's queue is its copy, entry for entry.
    window.workspace_->playRow(*tab, 10);
    QTRY_VERIFY_WITH_TIMEOUT(window.localPlayback()->state().queue_size == 8'000U, 10'000);
    auto queue = (*engine)->call("playback.queue");
    QVERIFY(queue.has_value());
    const auto& held = queue->at("entries");
    QCOMPARE(held.size(), std::size_t{8'000});
    QCOMPARE(held.at(10).value("entry", std::string{}),
             tab->model->rows()[10].entry_id.to_string());
    QCOMPARE(held.at(10).at("group").value("album_artist", std::string{}), std::string{"Someone"});
    QCOMPARE(summary(id).value("revision", std::uint64_t{0}), made_at + 1U);

    // A move split across calls resumes after the last identity actually sent.
    auto before = EnginePlayback::queuePrints(tab->model->rows());
    std::ranges::reverse(before);
    const auto calls = window.localPlayback()->editQueueCalls(before, tab->model->rows(),
                                                              QString::fromStdString(id));
    QVERIFY(calls.size() > 1);
    protocol::Json after = nullptr;
    std::size_t moved = 0;
    for (const auto& [method, params] : calls) {
        QCOMPARE(method, QStringLiteral("playback.edit_queue"));
        const auto& move = params.at("edits").front();
        QVERIFY(move.at("after") == after);
        after = move.at("move").back();
        moved += move.at("move").size();
    }
    QCOMPARE(moved, 7'999U);

    // A long working list also travels in batches and plays by identity.
    auto* scratch =
        window.workspace_->addList(persistence::ListDocument{.id = core::StableId::random(),
                                                             .name = "Long scratch",
                                                             .pinned = false,
                                                             .dirty = false,
                                                             .items = {}},
                                   true);
    std::vector<LocalTrackRow> copied = tab->model->rows();
    for (auto& row : copied) {
        row.entry_id = core::StableId::random();
    }
    scratch->model->appendRows(std::move(copied));
    window.workspace_->markTabDirty(*scratch);
    window.workspace_->persistNow(false);
    window.workspace_->playRow(*scratch, 7'000);
    QTRY_VERIFY_WITH_TIMEOUT(
        window.localPlayback()->state().queue_size == 8'000U &&
            window.localPlayback()->state().entry ==
                QString::fromStdString(scratch->model->rows()[7'000].entry_id.to_string()),
        10'000);
    queue = (*engine)->call("playback.queue");
    QVERIFY(queue.has_value());
    QCOMPARE(queue->at("entries").size(), std::size_t{8'000});
    QCOMPARE(queue->at("entries").at(7'999).value("entry", std::string{}),
             scratch->model->rows().back().entry_id.to_string());
    QCOMPARE(queue->at("entries").at(5'000).at("group").value("album", std::string{}),
             std::string{"An album of some length"});
    QCOMPARE(summary(scratch->document.id.to_string()).value("kind", std::string{}), "working");
    QCOMPARE(queue->at("list").get<std::string>(), scratch->document.id.to_string());
    // A middle insertion also spans several writes. Each acknowledgment
    // must describe just the prefix sent so far, with the old tail intact.
    std::vector<LocalTrackRow> extra(160);
    for (auto& row : extra) {
        row.raw_path = "/music/insert.flac";
        row.title = std::string(2'048, 'x');
    }
    tab->model->appendRows(std::move(extra), 25);
    window.workspace_->markTabDirty(*tab);
    tab->document.dirty = false;
    window.workspace_->persistNow(false);
    QTRY_VERIFY_WITH_TIMEOUT(
        summary(id).value("tracks", 0) == 8'160 && !window.workspace_->list_sync_->busy(), 30'000);
    QCOMPARE(entries(id), shown(*tab->model));
    QVERIFY2(!engine_.log().contains("refused a"), "nothing the window sent was too long");
    (*engine)->close();
}

// What another client does to a list open here reaches the tab: a
// change is shown, a deletion closes it. Edits made on both sides at once are
// not written over each other: the choice is asked.
void BenchMainWindowTest::EngineLists::anotherClientsListChangesReachTheWindow() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.localPlayback() != nullptr && window.localPlayback()->active());
    auto other = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(other.has_value());
    const auto revision = [&other](const std::string& id) {
        auto got = (*other)->call("list.get", protocol::Json{{"id", id}});
        return got ? got->value("revision", std::uint64_t{0}) : std::uint64_t{0};
    };

    auto* tab = window.workspace_->addList(persistence::ListDocument{.id = core::StableId::random(),
                                                                     .name = "Shared",
                                                                     .pinned = false,
                                                                     .dirty = false,
                                                                     .items = {}},
                                           true);
    const auto id = tab->document.id.to_string();
    const auto qid = QString::fromStdString(id);
    LocalTrackRow row;
    row.raw_path = "/music/shared/a.flac";
    row.title = "a";
    tab->model->appendRows({row});
    window.workspace_->persistNow(false);
    QTRY_VERIFY(revision(id) >= 1U);
    QTRY_VERIFY(!window.workspace_->list_sync_->busy());

    // Changed elsewhere: the tab shows it.
    QVERIFY(rewritten(**other, id, "Shared, renamed",
                      {"/music/shared/a.flac", "/music/shared/b.flac"}));
    QTRY_COMPARE(rowPaths(*tab->model),
                 (std::vector<std::string>{"/music/shared/a.flac", "/music/shared/b.flac"}));
    QCOMPARE(displayText(tab->document.name), QStringLiteral("Shared, renamed"));
    QVERIFY(!tab->document.dirty);

    // Edited to the same here and there at once -- as a sent file leaves both
    // -- before this window saves, or as it does: nothing to ask.
    for (const bool saving : {false, true}) {
        const auto entry = tab->model->rows().back().entry_id;
        auto rows = tab->model->rows();
        rows.pop_back();
        tab->model->replaceRows(std::move(rows));
        window.workspace_->markTabDirty(*tab);
        QVERIFY(tab->document.dirty);
        QVERIFY((*other)->call(
            "list.edit",
            protocol::Json{
                {"id", id},
                {"revision", revision(id)},
                {"edits", protocol::Json::array({protocol::Json{
                              {"remove", protocol::Json::array({entry.to_string()})}}})}}));
        if (saving) {
            window.workspace_->persistNow(false);
        }
        QTRY_VERIFY(!tab->document.dirty);
        QTRY_VERIFY(!window.workspace_->list_sync_->busy());
        QVERIFY(window.findChild<QMessageBox*>(QStringLiteral("bench-list-conflict")) == nullptr);
    }
    QCOMPARE(tab->model->rowCount(), 0);

    // Edited elsewhere, then here and there at once: asked.
    const auto theirs = revision(id);
    QVERIFY(rewritten(**other, id, "Shared, renamed", {"/music/shared/theirs.flac"}));
    // Their change reached this window, which had no edits of its own, so it
    // shows theirs; now edited here, unsaved.
    QTRY_COMPARE(rowPaths(*tab->model), std::vector<std::string>{"/music/shared/theirs.flac"});
    QTRY_VERIFY(!window.workspace_->list_sync_->busy());
    LocalTrackRow mine;
    mine.raw_path = "/music/shared/mine.flac";
    tab->model->appendRows({mine});
    window.workspace_->markTabDirty(*tab);
    // Theirs again, before the next autosave.
    QVERIFY(rewritten(**other, id, "Shared, renamed", {"/music/shared/again.flac"}));
    // The competing revision must be resolved.
    window.workspace_->persistNow(false);
    QTRY_VERIFY(window.findChild<QMessageBox*>(QStringLiteral("bench-list-conflict")) != nullptr);
    // A restart while this question is open must still detect the conflict.
    QCOMPARE(window.workspace_->list_sync_->revisionOf(tab->document.id), theirs + 1U);
    auto* question = window.findChild<QMessageBox*>(QStringLiteral("bench-list-conflict"));
    question->findChild<QAbstractButton*>(QStringLiteral("bench-list-conflict-copy"))->click();
    // Mine is a list of its own; the tab shows theirs.
    QTRY_COMPARE(rowPaths(*tab->model), std::vector<std::string>{"/music/shared/again.flac"});
    const auto copy =
        std::ranges::find_if(window.workspace_->list_tabs_, [](const auto& candidate) {
            return displayText(candidate->document.name) ==
                   QStringLiteral("Shared, renamed (mine)");
        });
    QVERIFY(copy != window.workspace_->list_tabs_.end());
    QCOMPARE(rowPaths(*(*copy)->model),
             (std::vector<std::string>{"/music/shared/theirs.flac", "/music/shared/mine.flac"}));
    const auto copy_id = (*copy)->document.id.to_string();
    window.workspace_->persistNow(false);
    QTRY_VERIFY((*other)->call("list.get", protocol::Json{{"id", copy_id}}).has_value());

    // Deleted elsewhere: the tab closes, with nothing asked.
    QVERIFY((*other)->call("list.delete", protocol::Json{{"id", id}}));
    QTRY_VERIFY(window.workspace_->tabForDocument(qid) == nullptr);
    (*other)->close();
}

// A file renamed while its tab is open: the engine gives its lists the new
// path, file after file, while the window reads the same tracks again, or its
// user edits the list. Those are not two versions of a list, so nothing is
// asked, and neither side's change is lost.
// From the menu of the list that plays, and shown there -- as another
// client's are.
void BenchMainWindowTest::EngineLists::tracksOfTheQueueAreLinked() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.localPlayback() != nullptr && window.localPlayback()->active());
    auto other = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(other.has_value());
    auto* tab = window.workspace_->addList(persistence::ListDocument{.id = core::StableId::random(),
                                                                     .name = "mixed",
                                                                     .pinned = false,
                                                                     .dirty = false,
                                                                     .items = {}},
                                           true);
    std::vector<LocalTrackRow> rows;
    for (const auto* name : {"one", "intro", "song", "last"}) {
        LocalTrackRow row;
        row.raw_path = std::string{"/music/together/"} + name + ".flac";
        row.title = name;
        rows.push_back(std::move(row));
    }
    tab->model->appendRows(std::move(rows));
    const auto action = [&] {
        QMenu menu;
        window.addLinkAction(&menu, tab->view);
        auto* made = menu.findChild<QAction*>(QStringLiteral("action-link-tracks"));
        const auto text = made->text();
        const auto enabled = made->isEnabled();
        if (enabled) {
            made->trigger();
        }
        return std::pair{text, enabled};
    };
    const auto select = [tab](const int first, const int last) {
        tab->view->selectionModel()->select(
            QItemSelection{tab->model->index(first, 0),
                           tab->model->index(last, tab->model->columnCount() - 1)},
            QItemSelectionModel::ClearAndSelect);
    };
    const auto mark = [tab](const int row) {
        return tab->model->index(row, 0).data(ui::track_linked_role).toInt();
    };
    select(1, 2);
    QCOMPARE(action(), (std::pair{QStringLiteral("Link tracks"), false}));

    window.workspace_->playRow(*tab, 0);
    QTRY_COMPARE(window.localPlayback()->state().queue_size, std::size_t{4});
    select(1, 1);
    QCOMPARE(action(), (std::pair{QStringLiteral("Link tracks"), false}));
    select(1, 2);
    QCOMPARE(action(), (std::pair{QStringLiteral("Link tracks"), true}));
    QTRY_COMPARE(mark(1), ui::track_linked | ui::track_linked_below);
    QCOMPARE(mark(2), ui::track_linked | ui::track_linked_above);
    QCOMPARE(mark(0), 0);
    QCOMPARE(mark(3), 0);

    // An edit of the tab goes to the queue, and leaves them together.
    tab->model->reorderRows({0}, 4);
    window.workspace_->markTabDirty(*tab);
    window.workspace_->syncEngineQueue();
    const auto groups = [&] {
        const auto answer = (*other)->call("playback.links");
        return answer ? engine::links_from_json(answer->at("groups"))
                      : std::vector<std::vector<core::StableId>>{};
    };
    const std::vector<std::vector<core::StableId>> expected{
        {tab->model->rows()[0].entry_id, tab->model->rows()[1].entry_id}};
    QTRY_VERIFY(!window.workspace_->list_sync_->busy());
    QCOMPARE(groups(), expected);

    // Parted by another client, they are here too; and by this one.
    QVERIFY((*other)->call("playback.unlink",
                           protocol::Json{{"entries", {expected[0][0].to_string()}}}));
    QTRY_COMPARE(mark(0), 0);
    select(0, 1);
    QCOMPARE(action(), (std::pair{QStringLiteral("Link tracks"), true}));
    QTRY_VERIFY(mark(0) != 0);
    select(1, 1);
    QCOMPARE(action(), (std::pair{QStringLiteral("Unlink tracks"), true}));
    QTRY_COMPARE(mark(0), 0);
}

void BenchMainWindowTest::EngineLists::filesRenamedUnderATabAskNothing() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.localPlayback() != nullptr && window.localPlayback()->active());
    auto other = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(other.has_value());
    auto* tab = window.workspace_->addList(persistence::ListDocument{.id = core::StableId::random(),
                                                                     .name = "test",
                                                                     .pinned = false,
                                                                     .dirty = false,
                                                                     .items = {}},
                                           true);
    const auto id = tab->document.id.to_string();
    const auto row_of = [](const std::string& path, const std::string& title) {
        LocalTrackRow row;
        row.raw_path = path;
        row.title = title;
        return row;
    };
    tab->model->appendRows(
        {row_of("/music/renamed/a.flac", "a"), row_of("/music/renamed/b.flac", "b")});
    window.workspace_->persistNow(false);
    const auto stored = [&other, &id] {
        std::pair<std::string, std::vector<std::string>> list;
        if (auto got = (*other)->call("list.get", protocol::Json{{"id", id}})) {
            list.first = got->value("name", std::string{});
            for (const auto& item : got->at("items")) {
                list.second.push_back(
                    protocol::decode_raw_path(item.at("path").get<std::string>()).value());
            }
        }
        return list;
    };
    QTRY_COMPARE(stored().second.size(), std::size_t{2});
    QTRY_VERIFY(!window.workspace_->list_sync_->busy());

    // Renamed on the engine, and the window changes the list before it hears.
    const auto renamed = [&](const std::string& from, const std::string& to,
                             const std::function<void()>& meanwhile) {
        QVERIFY((*other)->call(
            "list.relocate",
            protocol::Json{{"moves", protocol::Json::array({protocol::Json{
                                         {"from", protocol::encode_raw_path(from)},
                                         {"to", protocol::encode_raw_path(to)}}})}}));
        meanwhile();
    };
    const auto settled = [&](const std::string& name, const std::vector<std::string>& paths) {
        QTRY_COMPARE(rowPaths(*tab->model), paths);
        QTRY_COMPARE(stored(), std::pair(name, paths));
        QTRY_VERIFY(!window.workspace_->list_sync_->busy());
        QVERIFY(window.findChild<QMessageBox*>(QStringLiteral("bench-list-conflict")) == nullptr);
        QCOMPARE(displayText(tab->document.name), QString::fromStdString(name));
    };

    // Its tracks read again: no edit of anyone's.
    renamed("/music/renamed/a.flac", "/music/renamed/01.flac", [&] {
        auto rows = tab->model->rows();
        rows.back().title = "b, read again";
        tab->model->replaceRows(std::move(rows));
        window.workspace_->persistNow(false);
    });
    settled("test", {"/music/renamed/01.flac", "/music/renamed/b.flac"});
    QCOMPARE(tab->model->rows().back().title, std::string{"b, read again"});

    // A track added to it.
    renamed("/music/renamed/b.flac", "/music/renamed/02.flac", [&] {
        tab->model->appendRows({row_of("/music/renamed/c.flac", "c")});
        window.workspace_->markTabDirty(*tab);
        window.workspace_->persistNow(false);
    });
    settled("test", {"/music/renamed/01.flac", "/music/renamed/02.flac", "/music/renamed/c.flac"});

    // The tab given another name, and not saved yet when the window hears.
    renamed("/music/renamed/c.flac", "/music/renamed/03.flac",
            [&] { window.workspace_->renameList(*tab, QStringLiteral("other")); });
    settled("other",
            {"/music/renamed/01.flac", "/music/renamed/02.flac", "/music/renamed/03.flac"});
    (*other)->close();
}

// A list changed on its engine while this window was closed: the engine's
// version is what the tab shows when the window opens again, rather than the
// window's old copy being written back over it.
void BenchMainWindowTest::EngineLists::aListChangedWhileClosedIsTakenUpOnOpening() {
    std::string id;
    {
        BenchMainWindow window;
        window.show();
        QTRY_VERIFY(window.workspace_->lists_restored_);
        QTRY_VERIFY(window.localPlayback() != nullptr && window.localPlayback()->active());
        auto* tab =
            window.workspace_->addList(persistence::ListDocument{.id = core::StableId::random(),
                                                                 .name = "Kept",
                                                                 .pinned = false,
                                                                 .dirty = false,
                                                                 .items = {}},
                                       true);
        id = tab->document.id.to_string();
        LocalTrackRow row;
        row.raw_path = "/music/kept/old.flac";
        tab->model->appendRows({row});
        window.workspace_->persistNow(true);
        auto engine = protocol::Client::connect(protocol::Endpoint{
            .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
        QVERIFY(engine.has_value());
        QTRY_VERIFY((*engine)->call("list.get", protocol::Json{{"id", id}}).has_value());
        QTRY_VERIFY(!window.workspace_->list_sync_->busy());
        (*engine)->close();
    }
    auto other = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(other.has_value());
    QVERIFY(rewritten(**other, id, "Kept", {"/music/kept/new.flac"}));

    BenchMainWindow reopened;
    reopened.show();
    QTRY_VERIFY(reopened.workspace_->lists_restored_);
    auto* tab = reopened.workspace_->tabForDocument(QString::fromStdString(id));
    QVERIFY(tab != nullptr);
    QTRY_COMPARE(rowPaths(*tab->model), std::vector<std::string>{"/music/kept/new.flac"});
    QTRY_VERIFY(!reopened.workspace_->list_sync_->busy());
    auto stored = (*other)->call("list.get", protocol::Json{{"id", id}});
    QVERIFY(stored.has_value());
    QCOMPARE(stored->at("items").size(), std::size_t{1});
    (*other)->close();
}

// A playlist opens as a tab with a list of its own, holding all the entries do.
void BenchMainWindowTest::EngineLists::aPlaylistOpensAsATab() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.localPlayback() != nullptr && window.localPlayback()->active());
    auto other = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(other.has_value());
    auto items = listItems({"/music/elsewhere/1.flac", "/music/elsewhere/2.flac"});
    items[0]["logical"] = protocol::encode_raw_path("cue-v1:track-1");
    items[0]["segment"] = {{"start_sample", 123}, {"end_sample", 456}};
    items[0]["selection"] = {{"stream_index", 0}};
    items[0]["replay_gain"] = {{"track_gain_db", -3.251}, {"album_peak", 0.9123456}};
    items[0]["fields"] = {{"TRACKNUMBER", "03"}, {"TOTALDISCS", "60"}, {"UNKNOWN", "x"}};
    auto made = (*other)->call(
        "list.save",
        protocol::Json{{"name", "From elsewhere"}, {"kind", "saved"}, {"items", std::move(items)}});
    QVERIFY(made.has_value());
    const auto id = made->value("id", std::string{});

    const auto playlist = QString::fromStdString(id);
    window.workspace_->openPlaylist(EngineKey::local(), playlist);

    auto* tab = static_cast<ListTab*>(nullptr);
    QTRY_VERIFY((tab = window.workspace_->tabOfPlaylist(EngineKey::local(), playlist)) != nullptr);
    QVERIFY(tab->document.id.to_string() != id);
    QCOMPARE(rowPaths(*tab->model),
             (std::vector<std::string>{"/music/elsewhere/1.flac", "/music/elsewhere/2.flac"}));
    const auto opened = Workspace::engineItemsOf(*tab);
    const auto& cue = opened.front();
    QVERIFY(cue.segment && cue.source_selection && cue.replay_gain);
    QCOMPARE(cue.segment->start_sample, 123);
    QCOMPARE(*cue.segment->end_sample, 456);
    QCOMPARE(*cue.source_selection->stream_index, 0);
    QCOMPARE(*cue.replay_gain->track_gain_db, -3.251);
    QCOMPARE(*cue.replay_gain->album_peak, 0.9123456);
    const std::map<std::string, std::string> fields{{"TOTALDISCS", "60"}, {"TRACKNUMBER", "03"}};
    QCOMPARE(cue.fields, fields);
    const auto& rows = tab->model->rows();
    QCOMPARE(rows.front().track_number, std::string{"03"});
    const auto sent = window.localPlayback()->queueCalls(rows, {});
    QVERIFY(sent.front().second.at("entries")[0].at("replay_gain").at("track_gain_db") == -3.251);
    auto before = EnginePlayback::queuePrints(rows);
    auto without_gain = rows.front();
    without_gain.metadata.fields.clear();
    before.front().print = EnginePlayback::queuePrint(without_gain);
    const auto edits = window.localPlayback()->editQueueCalls(before, rows, {});
    QCOMPARE(edits.size(), std::size_t{1});
    const auto& update = edits.front().second.at("edits")[0].at("update");
    QCOMPARE(update.size(), std::size_t{1});
    QVERIFY(update[0].at("replay_gain").at("album_peak") == 0.9123456);
    auto changed = cue;
    changed.replay_gain->album_peak = 0.9123457;
    QVERIFY(EngineListSync::fingerprint(changed) != EngineListSync::fingerprint(cue));
    changed = cue;
    changed.fields["TRACKNUMBER"] = "04";
    QVERIFY(EngineListSync::fingerprint(changed) != EngineListSync::fingerprint(cue));
    window.workspace_->persistNow(false);
    QTRY_VERIFY(!window.workspace_->list_sync_->busy());
    for (const auto& list : {id, tab->document.id.to_string()}) {
        QCOMPARE((*other)->call("list.get", protocol::Json{{"id", list}})->value("revision", 0), 1);
    }
    (*other)->close();
}

// Taking tracks out of a tab leaves its playlist as it was; Save writes the
// tab over it, and closing the tab takes nothing of it.
void BenchMainWindowTest::EngineLists::aTabChangesItsPlaylistOnlyWhenSaved() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.localPlayback() != nullptr && window.localPlayback()->active());
    auto other = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(other.has_value());
    const auto made = (*other)->call(
        "list.save", protocol::Json{{"name", "Evening"},
                                    {"items", listItems({"/music/1.flac", "/music/2.flac"})}});
    QVERIFY(made.has_value());
    const auto id = QString::fromStdString(made->value("id", std::string{}));
    const auto tracks = [&other](const std::string& list) {
        const auto got = (*other)->call("list.get", protocol::Json{{"id", list}});
        return got ? got->value("tracks", -1) : -1;
    };
    window.workspace_->openPlaylist(EngineKey::local(), id);
    auto* tab = static_cast<ListTab*>(nullptr);
    QTRY_VERIFY((tab = window.workspace_->tabOfPlaylist(EngineKey::local(), id)) != nullptr);
    const auto title = [&] { return window.tabs_->tabText(window.tabs_->indexOf(tab->view)); };
    QCOMPARE(title(), QStringLiteral("Evening"));

    window.workspace_->removeRows(*tab, {0});
    window.workspace_->persistNow(false);
    const auto own = tab->document.id.to_string();
    QTRY_COMPARE(tracks(own), 1);
    QCOMPARE(tracks(id.toStdString()), 2);
    QVERIFY(title().contains(QLatin1Char('*')));

    // Clicked again under Playlists, it is the tab as it was left.
    window.workspace_->openPlaylist(EngineKey::local(), id);
    QCOMPARE(tab->model->rowCount(), 1);

    window.findChild<QAction*>(QStringLiteral("action-save-list"))->trigger();
    QTRY_COMPARE(tracks(id.toStdString()), 1);
    QTRY_COMPARE(title(), QStringLiteral("Evening"));

    window.closeTabAt(window.tabs_->indexOf(tab->view));
    QTRY_COMPARE(tracks(own), -1);
    QCOMPARE(tracks(id.toStdString()), 1);
    (*other)->close();
}

// A playlist changed elsewhere since its tab was opened, and one that only has
// the name given, are written over once that was asked.
void BenchMainWindowTest::EngineLists::savingAsksBeforeItOverwritesWhatItDidNotRead() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.localPlayback() != nullptr && window.localPlayback()->active());
    auto other = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(other.has_value());
    const auto store = [&other](const std::string& name, const std::vector<std::string>& paths) {
        return (*other)->call("list.save",
                              protocol::Json{{"name", name}, {"items", listItems(paths)}});
    };
    const auto evening = store("Evening", {"/music/1.flac"});
    const auto morning = store("Morning", {"/music/1.flac", "/music/2.flac"});
    QVERIFY(evening && morning);
    const auto id = evening->value("id", std::string{});
    const auto paths = [&other](const std::string& list) {
        std::vector<std::string> found;
        const auto got = (*other)->call("list.get", protocol::Json{{"id", list}});
        for (const auto& item : got ? got->at("items") : protocol::Json::array()) {
            found.push_back(*protocol::decode_raw_path(item.value("path", std::string{})));
        }
        return found;
    };
    window.workspace_->openPlaylist(EngineKey::local(), QString::fromStdString(id));
    auto* tab = static_cast<ListTab*>(nullptr);
    QTRY_VERIFY((tab = window.workspace_->tabOfPlaylist(EngineKey::local(),
                                                        QString::fromStdString(id))) != nullptr);
    LocalTrackRow row;
    row.raw_path = "/music/mine.flac";
    tab->model->appendRows({row});
    window.workspace_->markTabDirty(*tab);
    const std::vector<std::string> mine{"/music/1.flac", "/music/mine.flac"};
    const std::vector<std::string> theirs{"/music/theirs.flac"};
    QVERIFY((*other)->call(
        "list.save",
        protocol::Json{{"id", id}, {"name", "Evening"}, {"items", listItems(theirs)}}));

    const auto question = [&window] {
        return window.findChild<QMessageBox*>(QStringLiteral("bench-overwrite-playlist"));
    };
    auto* save = window.findChild<QAction*>(QStringLiteral("action-save-list"));
    save->trigger();
    QTRY_VERIFY(question() != nullptr);
    QCOMPARE(paths(id), theirs);
    question()->button(QMessageBox::Cancel)->click();
    QTRY_VERIFY(question() == nullptr);
    QCOMPARE(paths(id), theirs);
    save->trigger();
    QTRY_VERIFY(question() != nullptr);
    question()->button(QMessageBox::Yes)->click();
    QTRY_COMPARE(paths(id), mine);
    // The next question is not to be taken for this one, still on its way out.
    QTRY_VERIFY(question() == nullptr);

    // As “Morning”, which there is.
    window.findChild<QAction*>(QStringLiteral("action-save-list-as"))->trigger();
    QInputDialog* prompt = nullptr;
    QTRY_VERIFY((prompt = window.findChild<QInputDialog*>()) != nullptr);
    prompt->setTextValue(QStringLiteral("Morning"));
    prompt->accept();
    QTRY_VERIFY(question() != nullptr);
    const auto taken = morning->value("id", std::string{});
    QCOMPARE(paths(taken).size(), std::size_t{2});
    QVERIFY(paths(taken) != mine);
    question()->button(QMessageBox::Yes)->click();
    QTRY_COMPARE(paths(taken), mine);
    QTRY_COMPARE(tab->document.playlist.to_string(), taken);
    QCOMPARE(displayText(tab->document.name), QStringLiteral("Morning"));
    (*other)->close();
}

// Another window's tab shows here because it plays. Closing it here leaves it
// to that window.
void BenchMainWindowTest::EngineLists::anotherWindowsTabIsOnlyClosedHere() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.localPlayback() != nullptr && window.localPlayback()->active());
    auto other = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(other.has_value());
    const auto made =
        (*other)->call("list.save", protocol::Json{{"name", "Theirs"},
                                                   {"kind", "working"},
                                                   {"items", listItems({"/music/1.flac"})}});
    QVERIFY(made.has_value());
    const auto id = made->value("id", std::string{});
    QVERIFY((*other)->call("list.play", protocol::Json{{"id", id}, {"start", false}}));
    QTRY_COMPARE(window.localPlayback()->state().list, QString::fromStdString(id));
    window.workspace_->reattachToEngine();
    auto* tab = static_cast<ListTab*>(nullptr);
    QTRY_VERIFY((tab = window.workspace_->tabForDocument(QString::fromStdString(id))) != nullptr);
    QVERIFY(tab->document.borrowed);
    window.workspace_->closeList(*tab);
    window.workspace_->persistNow(false);
    QTRY_VERIFY(!window.workspace_->list_sync_->busy());
    QVERIFY((*other)->call("list.get", protocol::Json{{"id", id}}).has_value());
    (*other)->close();
}

// Tabs that were the saved list itself get a list of their own, so that
// closing one does not delete the playlist.
void BenchMainWindowTest::EngineLists::tabsThatWerePlaylistsAreParted() {
    auto other = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(other.has_value());
    const auto made = (*other)->call(
        "list.save",
        protocol::Json{{"name", "Kept"}, {"items", listItems({"/music/1.flac", "/music/2.flac"})}});
    QVERIFY(made.has_value());
    const auto id = made->value("id", std::string{});
    // As the window left it: the tab is the playlist, by its id.
    {
        TabStore store;
        persistence::ListItem item;
        item.source_reference = "/music/1.flac";
        store.writeRows(persistence::ListDocument{.id = core::StableId::parse(id).value(),
                                                  .name = "Kept",
                                                  .pinned = false,
                                                  .dirty = true,
                                                  .items = {item},
                                                  .engine = {}});
        store.flush();
    }
    const auto text = QString::fromStdString(id);
    const QJsonObject tab_state{{QStringLiteral("id"), text},
                                {QStringLiteral("engine"), QString{}},
                                {QStringLiteral("name"), QStringLiteral("S2VwdA==")},
                                {QStringLiteral("kind"), QStringLiteral("saved")},
                                {QStringLiteral("dirty"), true},
                                {QStringLiteral("revision"), QStringLiteral("1")}};
    QSettings{}.setValue(QStringLiteral("tabs/v1"),
                         QJsonDocument{QJsonObject{{QStringLiteral("tabs"), QJsonArray{tab_state}},
                                                   {QStringLiteral("active"), text}}}
                             .toJson(QJsonDocument::Compact));
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    auto* tab = window.workspace_->tabOfPlaylist(EngineKey::local(), text);
    QVERIFY(tab != nullptr && tab->document.id.to_string() != id);
    QCOMPARE(window.workspace_->tabForDocument(text), nullptr);
    QCOMPARE(rowPaths(*tab->model), std::vector<std::string>{"/music/1.flac"});
    QVERIFY(tab->document.modified);
    QCOMPARE(tab->document.playlist_revision, 1U);
    const auto own = tab->document.id.to_string();
    QTRY_VERIFY((*other)->call("list.get", protocol::Json{{"id", own}}).has_value());
    window.closeTabAt(window.tabs_->indexOf(tab->view));
    QTRY_VERIFY(!(*other)->call("list.get", protocol::Json{{"id", own}}).has_value());
    const auto kept = (*other)->call("list.get", protocol::Json{{"id", id}});
    QVERIFY(kept && kept->value("tracks", 0) == 2);
    (*other)->close();
}

// A list opened from its engine shows what the engine's library
// knows of each file -- every tag and the revision -- not only the few names
// the list was saved with, described after it opens.
void BenchMainWindowTest::EngineLists::aListFromTheEngineCarriesItsLibraryTags() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto music = media.filePath(QStringLiteral("music"));
    QVERIFY(QDir{}.mkpath(music));
    const auto file = music + QStringLiteral("/rich.flac");
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), file));
    const auto raw = QFile::encodeName(file).toStdString();
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.localPlayback() != nullptr && window.localPlayback()->active());
    auto catalogue = window.localCatalogue()->open();
    QVERIFY(catalogue->add_root(QFile::encodeName(music).toStdString()).has_value());
    persistence::LibraryScanProgress progress;
    QVERIFY(catalogue->scan({}, progress).has_value());

    auto other = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(other.has_value());
    auto items = listItems({raw, "/music/not-indexed/outside.flac"});
    items[0]["title"] = "Saved title";
    items[1]["title"] = "Outside";
    auto made = (*other)->call(
        "list.save",
        protocol::Json{{"name", "Described"}, {"kind", "saved"}, {"items", std::move(items)}});
    QVERIFY(made.has_value());
    const auto described = QString::fromStdString(made->value("id", std::string{}));
    window.workspace_->openPlaylist(EngineKey::local(), described);
    auto* tab = static_cast<ListTab*>(nullptr);
    QTRY_VERIFY((tab = window.workspace_->tabOfPlaylist(EngineKey::local(), described)) != nullptr);
    QTRY_COMPARE(tab->model->rowCount(), 2);
    const auto& rows = tab->model->rows();
    // The names it was saved with first, then the library's.
    QTRY_COMPARE(rows[0].title, std::string{"Metadata Fixture"});
    QCOMPARE(rows[0].album, std::string{"Rich Metadata"});
    QStringList names;
    for (const auto& field : rows[0].metadata.fields) {
        names.append(QString::fromStdString(field.canonical_name));
    }
    // Named as the library folds them, as a search's rows are.
    QVERIFY2(names.contains(QStringLiteral("musicbrainztrackid")), qPrintable(names.join(u',')));
    QVERIFY(rows[0].source_revision.has_value());
    QCOMPARE(rows[0].source_revision->size, static_cast<std::uint64_t>(QFileInfo{file}.size()));
    QCOMPARE(rows[1].title, std::string{"Outside"});
    QVERIFY(!rows[1].source_revision.has_value());

    // Described a part at a time: the indexed file comes after a part's worth
    // of others.
    std::vector<std::string> many;
    for (int index = 0; index < 2'000; ++index) {
        many.push_back("/music/not-indexed/" + std::to_string(index) + ".flac");
    }
    many.push_back(raw);
    auto long_list = (*other)->call(
        "list.save",
        protocol::Json{{"name", "Long"}, {"kind", "saved"}, {"items", listItems(many)}});
    QVERIFY(long_list.has_value());
    const auto long_id = QString::fromStdString(long_list->value("id", std::string{}));
    window.workspace_->openPlaylist(EngineKey::local(), long_id);
    auto* long_tab = static_cast<ListTab*>(nullptr);
    QTRY_VERIFY((long_tab = window.workspace_->tabOfPlaylist(EngineKey::local(), long_id)) !=
                nullptr);
    QTRY_COMPARE(long_tab->model->rowCount(), 2'001);
    QTRY_COMPARE(long_tab->model->rows().back().title, std::string{"Metadata Fixture"});
    (*other)->close();
}

// A file moved from this window is followed in every list of its
// engine -- one open in no window included -- and an engine that is away at
// the time is told when it is back.
void BenchMainWindowTest::EngineLists::aMoveIsFollowedInListsNotOpenHere() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.localPlayback() != nullptr && window.localPlayback()->active());
    const auto connect_other = [this] {
        return protocol::Client::connect(protocol::Endpoint{
            .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    };
    auto other = connect_other();
    QVERIFY(other.has_value());
    auto made = (*other)->call(
        "list.save",
        protocol::Json{{"name", "Not open here"},
                       {"kind", "saved"},
                       {"items", listItems({"/music/moving/a.flac", "/music/moving/b.flac"})}});
    QVERIFY(made.has_value());
    const auto id = made->value("id", std::string{});
    const auto paths = [&other, &id] {
        std::vector<std::string> found;
        auto got = (*other)->call("list.get", protocol::Json{{"id", id}});
        for (const auto& item :
             got ? got->value("items", protocol::Json::array()) : protocol::Json::array()) {
            found.push_back(*protocol::decode_raw_path(item.value("path", std::string{})));
        }
        return found;
    };
    const auto moved = [](const std::string& from, const std::string& to) {
        operations::FilePublicationCommitResult result;
        result.journal_id = core::StableId::random();
        result.source_raw_path = from;
        result.target_raw_path = to;
        return result;
    };

    window.workspace_->applyCommittedRelocation(
        moved("/music/moving/a.flac", "/music/moved/a.flac"));
    QTRY_COMPARE(paths(),
                 (std::vector<std::string>{"/music/moved/a.flac", "/music/moving/b.flac"}));
    QTRY_VERIFY(!QSettings{}.contains(QStringLiteral("lists/pending-relocations")));

    // Away during the move: kept, and handed over when it is back.
    (*other)->close();
    engine_.stop();
    QTRY_VERIFY(!window.localPlayback()->active());
    window.workspace_->applyCommittedRelocation(
        moved("/music/moving/b.flac", "/music/moved/b.flac"));
    QVERIFY(QSettings{}.contains(QStringLiteral("lists/pending-relocations")));
    QVERIFY2(engine_.start(), engine_.log().constData());
    QTRY_VERIFY_WITH_TIMEOUT(window.localPlayback()->active(), 10'000);
    other = connect_other();
    QVERIFY(other.has_value());
    QTRY_COMPARE_WITH_TIMEOUT(
        paths(), (std::vector<std::string>{"/music/moved/a.flac", "/music/moved/b.flac"}), 10'000);
    QTRY_VERIFY(!QSettings{}.contains(QStringLiteral("lists/pending-relocations")));
    (*other)->close();
}

void BenchMainWindowTest::EngineLists::aTabFollowsWhatOthersDoAndIsGoneWhenClosed() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.localPlayback() != nullptr && window.localPlayback()->active());
    auto engine = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(engine.has_value());
    const auto listed = [&engine](const std::string& id) {
        auto all = (*engine)->call("list.all");
        return all && std::ranges::any_of(all->value("lists", protocol::Json::array()),
                                          [&id](const protocol::Json& list) {
                                              return list.value("id", std::string{}) == id;
                                          });
    };
    auto* scratch =
        window.workspace_->addList(persistence::ListDocument{.id = core::StableId::random(),
                                                             .name = "Scratch",
                                                             .pinned = false,
                                                             .dirty = false,
                                                             .items = {}},
                                   true);
    const auto id = scratch->document.id.to_string();
    LocalTrackRow row;
    row.raw_path = "/music/scratch.flac";
    scratch->model->appendRows({row});
    window.workspace_->markTabDirty(*scratch);
    window.workspace_->persistNow(false);
    QTRY_VERIFY(!window.workspace_->list_sync_->busy());
    QTRY_VERIFY(listed(id));
    QTRY_VERIFY(!scratch->document.dirty);
    const auto from_phone =
        (*engine)->call("list.rename", protocol::Json{{"id", id}, {"name", "Phone"}});
    QVERIFY(from_phone);
    QTRY_COMPARE(scratch->document.name, "Phone");
    window.workspace_->list_sync_->reconnected(window.localPlayback());
    window.workspace_->persistNow(false);
    QTRY_VERIFY(!window.workspace_->list_sync_->busy());
    QCOMPARE(scratch->document.name, "Phone");
    window.closeTabAt(window.tabs_->indexOf(scratch->view));
    QTRY_VERIFY(!listed(id));
    QTRY_VERIFY(
        QSettings{}.value(QStringLiteral("lists/pending-removals")).toStringList().isEmpty());
    (*engine)->close();
}

// Closing the playlist that plays asks; confirmed, playback stops, and with
// the engine's queue empty nothing opens it again.
void BenchMainWindowTest::EngineLists::closingWhatPlaysAsksAndStops() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto path = media.filePath(QStringLiteral("long.wav"));
    write_wave(path, wave_sample_rate * 60U);
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.localPlayback() != nullptr && window.localPlayback()->active());
    window.localPlayback()->setVolume(0);
    auto* tab = window.workspace_->addScratchList("Party", EngineKey::local(), true);
    const auto id = QString::fromStdString(tab->document.id.to_string());
    LocalTrackRow row;
    row.raw_path = QFile::encodeName(path).toStdString();
    tab->model->appendRows({row});
    window.workspace_->markTabDirty(*tab);
    window.workspace_->playRow(*tab, 0);
    const auto state = [&window] { return window.localPlayback()->state(); };
    QTRY_COMPARE_WITH_TIMEOUT(state().status, QStringLiteral("playing"), 10'000);
    QTRY_VERIFY(window.workspace_->playsFrom(*tab));

    const auto answer = [&window](const QMessageBox::StandardButton button) {
        window.closeCurrentTab();
        auto* box = window.findChild<QMessageBox*>(QStringLiteral("bench-close-playing"));
        if (box == nullptr) {
            return false;
        }
        QTest::mouseClick(box->button(button), Qt::LeftButton);
        return true;
    };
    QVERIFY(answer(QMessageBox::Cancel));
    QCOMPARE(window.workspace_->tabForDocument(id), tab);
    QCOMPARE(state().status, QStringLiteral("playing"));
    QTRY_VERIFY(window.findChild<QMessageBox*>(QStringLiteral("bench-close-playing")) == nullptr);

    QVERIFY(answer(QMessageBox::Yes));
    QTRY_VERIFY(window.workspace_->tabForDocument(id) == nullptr);
    QTRY_COMPARE(state().status, QStringLiteral("stopped"));
    QTRY_COMPARE(state().queue_size, std::size_t{0});
    QTRY_VERIFY(!window.localPlayback()->settling());
    window.workspace_->reattachToEngine();
    QCoreApplication::processEvents();
    QVERIFY(window.workspace_->tabForDocument(id) == nullptr);
    auto engine = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(engine.has_value());
    QVERIFY(!(*engine)->call("list.get", protocol::Json{{"id", id.toStdString()}}));
    (*engine)->close();
}

// Deleted by another client while this window was writing it: the delete
// was taken for this window's own write and ignored, the tab stayed, and its
// next write made the list again -- on the phone, a list that would not go.
void BenchMainWindowTest::EngineLists::aListDeletedElsewhereWhileBeingWrittenStaysDeleted() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.localPlayback() != nullptr && window.localPlayback()->active());
    auto engine = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(engine.has_value());
    const auto listed = [&engine](const std::string& id) {
        auto all = (*engine)->call("list.all");
        return all && std::ranges::any_of(all->value("lists", protocol::Json::array()),
                                          [&id](const protocol::Json& list) {
                                              return list.value("id", std::string{}) == id;
                                          });
    };
    auto* scratch =
        window.workspace_->addList(persistence::ListDocument{.id = core::StableId::random(),
                                                             .name = "Scratch",
                                                             .pinned = false,
                                                             .dirty = false,
                                                             .items = {}},
                                   true);
    const auto id = scratch->document.id.to_string();
    LocalTrackRow row;
    row.raw_path = "/music/one.flac";
    scratch->model->appendRows({row});
    window.workspace_->persistNow(false);
    QTRY_VERIFY(listed(id));
    QTRY_VERIFY(!window.workspace_->list_sync_->busy());

    // Changed here and being written; deleted there, and told so before the
    // write has answered.
    row.raw_path = "/music/two.flac";
    scratch->model->appendRows({row});
    window.workspace_->persistNow(false);
    QVERIFY(window.workspace_->list_sync_->busy());
    QVERIFY((*engine)->call("list.delete", protocol::Json{{"id", id}}).has_value());
    window.workspace_->list_sync_->listChanged(window.localPlayback(), QString::fromStdString(id),
                                               0, true);

    QTRY_VERIFY(window.workspace_->tabForDocument(QString::fromStdString(id)) == nullptr);
    QTRY_VERIFY(!window.workspace_->list_sync_->busy());
    window.workspace_->persistNow(false);
    QTRY_VERIFY(!window.workspace_->list_sync_->busy());
    QVERIFY(!listed(id));
    (*engine)->close();
}

// What changes in the playing tab reaches the engine's queue as the
// edits it is -- so an entry the engine let go of meanwhile (consumed, say)
// is not brought back by sending the tab whole.
void BenchMainWindowTest::EngineLists::aPlayingTabsEditsReachTheQueueAsEdits() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.localPlayback() != nullptr && window.localPlayback()->active());
    auto other = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(other.has_value());
    const auto queued = [&other] {
        std::vector<std::string> entries;
        auto queue = (*other)->call("playback.queue");
        for (const auto& entry :
             queue ? queue->value("entries", protocol::Json::array()) : protocol::Json::array()) {
            entries.push_back(entry.value("entry", std::string{}));
        }
        return entries;
    };
    auto* tab = window.workspace_->addList(persistence::ListDocument{.id = core::StableId::random(),
                                                                     .name = "Playing",
                                                                     .pinned = false,
                                                                     .dirty = false,
                                                                     .items = {}},
                                           true);
    std::vector<LocalTrackRow> made;
    for (int index = 0; index < 5; ++index) {
        LocalTrackRow row;
        row.raw_path = "/music/playing/" + std::to_string(index) + ".flac";
        row.title = "Track " + std::to_string(index);
        row.duration_ms = 60'000;
        made.push_back(std::move(row));
    }
    tab->model->appendRows(std::move(made));
    std::vector<std::string> ids;
    for (const auto& row : tab->model->rows()) {
        ids.push_back(row.entry_id.to_string());
    }
    window.workspace_->playRow(*tab, 1);
    QTRY_VERIFY_WITH_TIMEOUT(queued() == ids, 10'000);
    // The window follows this exact playlist, even as the speaker consumes it.
    QTRY_COMPARE(window.localPlayback()->state().list,
                 QString::fromStdString(tab->document.id.to_string()));

    // Let go of on the engine -- as consume does -- before the window hears.
    QVERIFY((*other)->call(
        "playback.edit_queue",
        protocol::Json{{"list", tab->document.id.to_string()},
                       {"edits", protocol::Json::array({protocol::Json{{"remove", {ids[4]}}}})}}));
    // And now a row taken out here.
    tab->model->removeRowIndexes({0});
    window.workspace_->markTabDirty(*tab);
    QTRY_VERIFY(queued() == (std::vector<std::string>{ids[1], ids[2], ids[3]}));
    (*other)->close();
}

// A save writes a list's items only when they changed since the last save:
// two kept searches of 66,841 tracks had every save -- a rating, a tab
// switch -- rewrite 3.2 million rows, and the window froze on every start.
void BenchMainWindowTest::EngineLists::aSaveWritesOnlyListsThatChanged() {
    const auto rows = [](const int count, const std::string& folder) {
        std::vector<LocalTrackRow> made;
        for (int index = 0; index < count; ++index) {
            LocalTrackRow row;
            row.raw_path = "/music/" + folder + "/" + std::to_string(index) + ".flac";
            row.title = "Track " + std::to_string(index);
            made.push_back(std::move(row));
        }
        return made;
    };
    const auto document = [](const std::string& name) {
        return persistence::ListDocument{.id = core::StableId::random(),
                                         .name = name,
                                         .pinned = false,
                                         .dirty = false,
                                         .items = {}};
    };
    const auto carries_items = [](BenchMainWindow& window, const core::StableId& id) {
        for (const auto& write : window.workspace_->collectWrites()) {
            if (write.document.id == id) {
                return std::optional{write.items};
            }
        }
        return std::optional<bool>{};
    };
    core::StableId big_id;
    core::StableId small_id;
    {
        BenchMainWindow window;
        window.show();
        QTRY_VERIFY(window.workspace_->lists_restored_);
        auto* big = window.workspace_->addList(document("Big"), false);
        auto* small = window.workspace_->addList(document("Small"), false);
        big_id = big->document.id;
        small_id = small->document.id;
        // Larger than one part of a restore, which is made in parallel.
        big->model->appendRows(rows(5000, "big"));
        small->model->appendRows(rows(2, "small"));
        QCOMPARE(carries_items(window, big_id), std::optional{true});
        window.workspace_->persistNow(true);
        // Saved and unchanged: headers only.
        QCOMPARE(carries_items(window, big_id), std::optional{false});
        QCOMPARE(carries_items(window, small_id), std::optional{false});
        // One list edited: its items, and only its.
        small->model->appendRows(rows(1, "more"));
        QCOMPARE(carries_items(window, small_id), std::optional{true});
        QCOMPARE(carries_items(window, big_id), std::optional{false});
        // Renamed: written whole, as an engine's copy names it.
        big->document.name = "Big, renamed";
        QCOMPARE(carries_items(window, big_id), std::optional{true});
        window.workspace_->persistNow(true);
        QCOMPARE(carries_items(window, big_id), std::optional{false});
    }
    // Restored as stored, and stored right: nothing to write again.
    BenchMainWindow reopened;
    reopened.show();
    QTRY_VERIFY(reopened.workspace_->lists_restored_);
    auto* big = reopened.workspace_->tabForDocument(big_id);
    auto* small = reopened.workspace_->tabForDocument(small_id);
    QVERIFY(big != nullptr && small != nullptr);
    QCOMPARE(big->model->rows().size(), std::size_t{5000});
    // In order, across the parts it was restored in.
    for (const std::size_t index : {std::size_t{0}, std::size_t{2047}, std::size_t{2048},
                                    std::size_t{4096}, std::size_t{4999}}) {
        QCOMPARE(QString::fromStdString(big->model->rows()[index].raw_path),
                 QStringLiteral("/music/big/%1.flac").arg(index));
    }
    QCOMPARE(displayText(big->document.name), QStringLiteral("Big, renamed"));
    QCOMPARE(small->model->rows().size(), std::size_t{3});
    QCOMPARE(carries_items(reopened, big_id), std::optional{false});
    QCOMPARE(carries_items(reopened, small_id), std::optional{false});
    // Header-only writes still sync working playlists restored from the cache.
    QTRY_VERIFY(reopened.workspace_->list_sync_->revisionOf(small_id) > 0);
    reopened.closeTabAt(reopened.tabs_->indexOf(big->view));
    reopened.closeTabAt(reopened.tabs_->indexOf(small->view));
    reopened.workspace_->persistNow(true);
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::EngineLists)

#include "window_engine_lists_test.moc"
