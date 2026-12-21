// SPDX-License-Identifier: GPL-3.0-only

// Playing a track in the workspace drives the engine's
// player rather than the window's own.
//
// This is the observable the whole phase exists for. Until now the engine
// served the library and said nothing when music played, which from the
// outside is indistinguishable from the engine not being used at all.
//
// What is asserted is the command reaching the engine and the order it
// arrives in -- not that sound comes out. Starting audio needs a device, and
// a test that skips itself on a headless machine proves nothing there; the
// queue the engine was handed and the entry it was asked to play are
// device-independent and are exactly the thing that was missing.

#include "bench/bench_main_window.hpp"
#include "bench/local_list_model.hpp"
#include "bench/settings_dialog.hpp"
#include "trackknife/core/stable_id.hpp"
#include "trackknife/engine/catalogue_methods.hpp"
#include "trackknife/engine/file_work_methods.hpp"
#include "trackknife/engine/list_methods.hpp"
#include "trackknife/engine/local_catalogue.hpp"
#include "trackknife/engine/playback_methods.hpp"
#include "trackknife/engine/player.hpp"
#include "trackknife/engine/server.hpp"
#include "trackknife/engine/workspace.hpp"
#include "trackknife/protocol/message.hpp"
#include "trackknife/protocol/version.hpp"
#include "uicommon/track_row_roles.hpp"
#include "workspace/desktop_presence.hpp"
#include "workspace/output_choices.hpp"
#include "workspace/workspace.hpp"

#include <QAction>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTableView>
#include <QTemporaryDir>
#include <QtTest>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace trackknife::bench {

namespace core = trackknife::core;
namespace engine = trackknife::engine;
namespace protocol = trackknife::protocol;

namespace {

// Whether the engine actually started playing, given time to. A skip decided
// too early is a skip on a loaded machine that has audio, and a skipped test
// cannot catch the regression it exists for -- so "no output here" is only
// concluded after the play command has had every chance to land.
bool engine_started(const std::unique_ptr<engine::Player>& player) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while (std::chrono::steady_clock::now() < deadline) {
        if (!player->state().entry.is_nil()) {
            return true;
        }
        QTest::qWait(10);
    }
    return false;
}

bool materialize_audio_fixture(const QString& encoded_name, const QString& output_path) {
    QFile source{QStringLiteral(MELODY_AUDIO_FIXTURE_DIR) + QLatin1Char('/') + encoded_name};
    if (!source.open(QIODevice::ReadOnly)) {
        return false;
    }
    const auto decoded = QByteArray::fromBase64(source.readAll());
    QFile output{output_path};
    return !decoded.isEmpty() && output.open(QIODevice::WriteOnly) &&
           output.write(decoded) == decoded.size();
}

// Every playback method, recorded and then handled for real. Wrapping the
// dispatcher rather than replacing handlers keeps the engine's actual
// behaviour in the loop: the queue below is the one the real handler built.
class RecordingEngine final {
  public:
    explicit RecordingEngine(engine::Player& player) {
        engine::register_playback_methods(inner_, player);
        engine::register_list_methods(inner_, workspace_, {}, player);
        // Asked of the dispatcher rather than listed here. A hand-written list
        // silently drops a method added later, which reads as the feature not
        // working -- twice while this was being built.
        for (const auto& name : inner_.methods()) {
            outer_.on(name, [this, name](const protocol::Json& params) {
                record(name);
                const protocol::Request forwarded{.id = 1, .method = name, .params = params};
                auto response = inner_.dispatch(forwarded);
                if (response.error) {
                    core::Error failure;
                    failure.code = protocol::error_code_from_name(response.error->code);
                    failure.message = response.error->message;
                    return core::Result<protocol::Json>{std::unexpected(std::move(failure))};
                }
                auto answer = *response.result;
                // An answer made before a state the client already has, as
                // one carried on another thread can be.
                if (stale_answers_.load() && answer.is_object() && answer.contains("sequence")) {
                    answer["sequence"] = 1;
                    answer["volume_percent"] = 99;
                }
                return core::Result<protocol::Json>{std::move(answer)};
            });
        }
        // And a library, as every engine has, which fills the
        // rows of its lists -- not recorded, it is not playback.
        catalogue_ = std::make_unique<engine::LocalCatalogue>(std::filesystem::path{
            library_.filePath(QStringLiteral("library.sqlite3")).toStdString()});
        static_cast<void>(catalogue_->prepare());
        engine::register_catalogue_methods(outer_, *catalogue_);
        // And file work, as every engine does: files opened in a window are
        // walked and read by it.
        engine::register_file_work_methods(
            outer_, std::filesystem::path{
                        library_.filePath(QStringLiteral("state.sqlite3")).toStdString()});
        // An engine of this build's protocol and level, as every engine says.
        outer_.on("engine.info", [](const protocol::Json&) {
            return core::Result<protocol::Json>{
                protocol::Json{{"name", "recorder"},
                               {"protocol", protocol::protocol_version},
                               {"level", protocol::protocol_level}}};
        });
    }

    [[nodiscard]] protocol::Dispatcher& dispatcher() noexcept { return outer_; }
    void answerStale(const bool stale) { stale_answers_.store(stale); }

    // Commands as the engine saw them, in arrival order. State queries are
    // excluded: the client polls those, and they would bury the sequence.
    [[nodiscard]] std::vector<std::string> commands() const {
        const std::lock_guard guard{mutex_};
        return commands_;
    }

  private:
    void record(const std::string& method) {
        if (method == "playback.state") {
            return;
        }
        const std::lock_guard guard{mutex_};
        commands_.push_back(method);
    }

    QTemporaryDir library_;
    engine::Workspace workspace_{
        engine::Workspace::open(
            std::filesystem::path{library_.filePath(QStringLiteral("lists.sqlite3")).toStdString()})
            .value()};
    std::unique_ptr<engine::LocalCatalogue> catalogue_;
    protocol::Dispatcher inner_;
    protocol::Dispatcher outer_;
    mutable std::mutex mutex_;
    std::vector<std::string> commands_;
    std::atomic_bool stale_answers_{false};
};

} // namespace

class EnginePlaybackTest final : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase();
    void cleanup();
    void onlyTheControlledSpeakerStaysVisibleOffline();
    void controlShowsTheSpeakersPlaylistOnce();
    void temporaryTabsFollowTheirQueues();
    void playingATrackDrivesTheEnginesPlayer();
    void modesAndReplayGainReachTheEngine();
    void upNextDecidesWhatTheEnginePlaysNext();
    void aNewWindowShowsTheEnginesSavedAsks();
    void editingThePlayingListReachesTheEngine();
    void aSameSizeReplacementElsewhereReachesTheList();
    void consumeOnlyDropsTheRowFromTheSpeaker();
    void aNewWindowAttachesToWhatTheEngineIsPlaying();
    void anEngineQueueNoListHoldsBecomesATab();
    void anOlderStateIsNotTakenOverANewerOne();
    void anEngineOfAnotherProtocolOrAnOlderLevelIsNotUsed();

  private:
    QTemporaryDir settings_directory_;
};

// The window persists its lists and reads them back at startup, so without
// its own settings and data directory this would open the developer's actual
// workspace -- and inherit whatever tabs were last left open.
void EnginePlaybackTest::initTestCase() {
    QVERIFY(settings_directory_.isValid());
    QCoreApplication::setOrganizationName(QStringLiteral("TrackknifeTests"));
    QCoreApplication::setApplicationName(QStringLiteral("trackknife-engine-playback-tests"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings_directory_.path());
    QStandardPaths::setTestModeEnabled(true);
    // The engine keeps its state in the test's own folder, as the
    // window opens it: not the shared default, nor its socket.
    qputenv("MELODY_STATE_DIR",
            QFile::encodeName(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)));
    QDir{QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)}.removeRecursively();
}

void EnginePlaybackTest::cleanup() {
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QSettings settings;
    settings.clear();
    settings.sync();
    QDir{QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)}.removeRecursively();
}

void EnginePlaybackTest::onlyTheControlledSpeakerStaysVisibleOffline() {
    Workspace workspace;
    auto& choices = *workspace.outputs_;
    EnginePlayback::State state;
    state.outputs.resize(2);
    auto& local = state.outputs.front();
    local.id = "local";
    local.local = true;
    local.selected = true;
    local.online = true;
    auto& phone = state.outputs.back();
    phone.id = "agent:Phone";
    phone.name = "Phone";
    phone.occupied = true;
    phone.stamp = "phone-queue";

    QVERIFY(choices.takeOutputs(state).shown.isEmpty());
    QVERIFY(!choices.outputMenu().speakers_shown);
    phone.online = true;
    QVERIFY(choices.takeOutputs(state).menu_changed);
    QCOMPARE(choices.outputMenu().speakers.size(), 2U);
    phone.online = false;
    QVERIFY(choices.takeOutputs(state).menu_changed);
    QVERIFY(choices.outputMenu().speakers.empty());
    QVERIFY(!choices.takeOutputs(state).menu_changed);

    // Reopening a queue on a disconnected phone must still allow moving it.
    local.selected = false;
    phone.selected = true;
    QVERIFY(choices.takeOutputs(state).shown.contains(QStringLiteral("offline")));
    const auto menu = choices.outputMenu();
    QCOMPARE(menu.speakers.size(), 2U);
    QVERIFY(menu.speakers.back().checked);
    QCOMPARE(menu.speakers.front().source_stamp, phone.stamp);
}

void EnginePlaybackTest::controlShowsTheSpeakersPlaylistOnce() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const std::filesystem::path socket{
        directory.filePath(QStringLiteral("engine.sock")).toStdString()};
    auto player = engine::Player::create();
    QVERIFY(player.has_value());
    RecordingEngine recorder{**player};
    LocalTrackRow track;
    track.raw_path = "/shared.flac";
    recorder.dispatcher().on("outputs.control", [](const protocol::Json& params) {
        return core::Result<protocol::Json>{protocol::Json{{"playback", params.at("id")}}};
    });
    recorder.dispatcher().on(
        "playback.state", [entry = track.entry_id.to_string()](const protocol::Json& params) {
            if (params.value("playback", std::string{}) == "caprica") {
                return core::Result<protocol::Json>{protocol::Json{{"playback", "caprica"},
                                                                   {"status", "paused"},
                                                                   {"entry", entry},
                                                                   {"queue_size", 2}}};
            }
            return core::Result<protocol::Json>{
                protocol::Json{{"playback", "main"}, {"status", "stopped"}}};
        });
    auto server = engine::Server::listen(socket, recorder.dispatcher());
    QVERIFY(server.has_value());
    (*server)->start();
    QSettings{}.setValue(QLatin1String(SettingsDialog::library_local_engine_socket_key),
                         QString::fromStdString(socket.string()));

    BenchMainWindow window;
    window.show();
    auto& workspace = window.workspace();
    QTRY_VERIFY(workspace.lists_restored_ && workspace.playingOnEngine());
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QVERIFY(tabs != nullptr);
    // The same song in two lists, and twice in the one Caprica is playing.
    LocalTrackRow other;
    other.raw_path = track.raw_path;
    auto* browsing = workspace.addScratchList("Browsing", EngineKey::local(), true);
    browsing->model->replaceRows({other});
    auto* album = workspace.addScratchList("Album", EngineKey::local(), false);
    album->model->replaceRows({other, track});
    QCOMPARE(tabs->currentWidget(), browsing->view);
    const auto count = tabs->count();

    workspace.transport_->selectOutput("caprica", true);
    QTRY_COMPARE(tabs->currentWidget(), album->view);
    QCOMPARE(tabs->count(), count);
    QVERIFY(workspace.tabChrome(*album).playing);
    QCOMPARE(album->view->currentIndex().row(), 1);
    QVERIFY(album->model->index(1, 0).data(ui::track_current_role).toBool());

    tabs->setCurrentWidget(browsing->view);
    emit workspace.transport_->changed();
    QCOMPARE(tabs->currentWidget(), browsing->view);
    workspace.transport_->selectOutput("main", true);
    QTRY_VERIFY(workspace.transport_->state().entry.isEmpty());
    QCOMPARE(tabs->currentWidget(), browsing->view);
    QVERIFY(!workspace.tabChrome(*album).playing);
    QVERIFY(!album->model->index(1, 0).data(ui::track_current_role).toBool());
    (*server)->stop();
}

void EnginePlaybackTest::temporaryTabsFollowTheirQueues() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const std::filesystem::path socket{
        directory.filePath(QStringLiteral("engine.sock")).toStdString()};
    auto player = engine::Player::create();
    QVERIFY(player.has_value());
    RecordingEngine recorder{**player};
    engine::QueueEntry track;
    track.source.raw_path = "/shared.flac";
    (*player)->replace_queue({track});
    auto& dispatcher = recorder.dispatcher();
    dispatcher.on("outputs.control", [](const protocol::Json& params) {
        return core::Result<protocol::Json>{protocol::Json{{"playback", params.at("id")}}};
    });
    // Both queues share the very same entry. Only the player identifies a temporary tab.
    dispatcher.on("playback.state",
                  [entry = track.entry_id.to_string()](const protocol::Json& params) {
                      const auto id = params.value("playback", std::string{"main"});
                      protocol::Json state{{"playback", id}};
                      if (id != "main") {
                          state["status"] = "paused";
                          state["entry"] = entry;
                          state["queue_size"] = 1;
                      }
                      return core::Result<protocol::Json>{std::move(state)};
                  });
    std::atomic_bool moved{false};
    dispatcher.on("outputs.select", [&moved](const protocol::Json& params) {
        moved.store(true);
        return core::Result<protocol::Json>{protocol::Json{{"playback", params.at("playback")}}};
    });
    dispatcher.on("outputs.list", [&moved](const protocol::Json&) {
        const bool swapped = moved.load();
        const auto speakers = protocol::Json::array({{{"id", "a"},
                                                      {"name", "Caprica"},
                                                      {"online", true},
                                                      {"playback", swapped ? "two" : "one"}},
                                                     {{"id", "b"},
                                                      {"name", "Phone"},
                                                      {"online", true},
                                                      {"playback", swapped ? "one" : "two"}}});
        return core::Result<protocol::Json>{protocol::Json{{"outputs", speakers}}};
    });
    auto server = engine::Server::listen(socket, dispatcher);
    QVERIFY(server.has_value());
    (*server)->start();
    QSettings{}.setValue(QLatin1String(SettingsDialog::library_local_engine_socket_key),
                         QString::fromStdString(socket.string()));
    BenchMainWindow window;
    window.show();
    auto& workspace = window.workspace();
    QTRY_VERIFY(workspace.lists_restored_ && workspace.playingOnEngine());
    auto* mine = workspace.addScratchList("Playing on Caprica", EngineKey::local(), true);
    const auto count = workspace.list_tabs_.size();
    auto* playback = workspace.transport_;
    playback->selectOutput("one", true);
    QTRY_COMPARE(workspace.list_tabs_.size(), count + 1);
    auto* first = workspace.list_tabs_.back().get();
    QCOMPARE(first->document.name, "Playing on Caprica");
    QVERIFY(!first->document.dirty);
    QCOMPARE(mine->model->rowCount(), 0);
    playback->selectOutput("two", true);
    QTRY_COMPARE(workspace.list_tabs_.size(), count + 2);
    auto* second = workspace.list_tabs_.back().get();
    QCOMPARE(second->document.name, "Playing on Phone");
    QCOMPARE(workspace.collectWrites().size(), count);

    playback->selectOutput("a");
    QTRY_COMPARE(second->document.name, "Playing on Caprica");
    QCOMPARE(first->document.name, "Playing on Phone");
    QCOMPARE(mine->document.name, "Playing on Caprica");
    workspace.renameList(*second, QStringLiteral("Favorites"));
    QCOMPARE(workspace.collectWrites().size(), count + 1);
    QVERIFY(second->queue_playback.empty());
    // On the other speaker, a real playlist now holds what plays.
    playback->selectOutput("one", true);
    QTRY_COMPARE(workspace.list_tabs_.size(), count + 1);
    QCOMPARE(workspace.list_tabs_.back().get(), second);
    QCOMPARE(second->document.name, "Favorites");
    QCOMPARE(second->model->rowCount(), 1);
    (*server)->stop();
}

void EnginePlaybackTest::playingATrackDrivesTheEnginesPlayer() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto media = directory.filePath(QStringLiteral("played.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), media));
    const auto encoded = QFile::encodeName(media);
    const std::string raw_path{encoded.constData(), static_cast<std::size_t>(encoded.size())};

    const std::filesystem::path socket{
        (directory.path() + QStringLiteral("/engine.sock")).toStdString()};
    auto player = engine::Player::create();
    QVERIFY(player.has_value());
    RecordingEngine recorder{**player};
    auto server = engine::Server::listen(socket, recorder.dispatcher());
    QVERIFY(server.has_value());
    (*server)->start();

    QSettings{}.setValue(QLatin1String(SettingsDialog::library_local_engine_socket_key),
                         QString::fromStdString(socket.string()));

    BenchMainWindow window;
    window.show();
    window.workspace().openLocalPaths({raw_path});

    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QVERIFY(tabs != nullptr);
    QTRY_COMPARE(tabs->count(), 1);
    auto* view = qobject_cast<QTableView*>(tabs->currentWidget());
    QVERIFY(view != nullptr);
    auto* model = qobject_cast<LocalListModel*>(view->model());
    QVERIFY(model != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(model->rowCount(), 1, 5'000);

    // The engine's player is empty until the user plays something: connecting
    // must not have handed it anything.
    QCOMPARE((*player)->queue().size(), std::size_t{0});

    const auto expected = model->rows().front().entry_id;
    emit view->doubleClicked(model->index(0, 0));

    QTRY_VERIFY_WITH_TIMEOUT(!(*player)->queue().empty(), 5'000);
    QCOMPARE((*player)->queue().size(), std::size_t{1});
    QCOMPARE((*player)->queue().front().source.raw_path, raw_path);
    // The row's identity travelled, so the engine's queue and the
    // model name the same entry rather than each minting its own.
    QVERIFY2((*player)->queue().front().entry_id == expected,
             "the engine invented its own identity for the entry");

    // And in this order. A play naming an entry the engine has not been given
    // yet is answered not_found, which loses the track silently. Positions
    // rather than indices, because the window also hands over its settings
    // when it connects.
    const auto position = [&recorder](const char* method) {
        const auto seen = recorder.commands();
        const auto found = std::find(seen.begin(), seen.end(), std::string{method});
        return found == seen.end() ? -1 : static_cast<int>(std::distance(seen.begin(), found));
    };
    QTRY_VERIFY_WITH_TIMEOUT(position("list.play") >= 0, 5'000);
    QVERIFY(position("list.save") >= 0);
    QVERIFY2(position("list.save") < position("list.play"),
             "the playlist must reach the engine before playback");
    QCOMPARE(position("playback.replace_queue"), -1);

    (*server)->stop();
}

// ReplayGain is the engine's: the saved setting reaches it on connecting, and
// a change another client makes reaches the window rather than being
// overwritten by it.
void EnginePlaybackTest::modesAndReplayGainReachTheEngine() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const std::filesystem::path socket{
        (directory.path() + QStringLiteral("/engine.sock")).toStdString()};
    auto player = engine::Player::create();
    QVERIFY(player.has_value());
    RecordingEngine recorder{**player};
    auto server = engine::Server::listen(socket, recorder.dispatcher());
    QVERIFY(server.has_value());
    (*server)->start();
    // State pushed as melodyd pushes it, so a change another client makes
    // reaches the window -- and an engine's own default arrives first, as it
    // does on a real start.
    engine::PlaybackWatcher watcher{**player, (*server)->sink()};
    watcher.start();
    QSettings{}.setValue(QLatin1String(SettingsDialog::library_local_engine_socket_key),
                         QString::fromStdString(socket.string()));
    // As if the user had chosen album gain in an earlier session.
    QSettings{}.setValue(QStringLiteral("playback/local-replaygain"), QStringLiteral("album"));
    // Read by the workspace itself, whichever window is drawn over it: the Qt
    // Quick window once came up with ReplayGain off.
    {
        const Workspace bare;
        QCOMPARE(bare.resolvedReplayGain(), audio::ReplayGainMode::album);
    }

    // A list tab, because the mode buttons belong to local playback and are
    // hidden while an MPD tab is on screen.
    const auto media = directory.filePath(QStringLiteral("played.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), media));
    const auto encoded = QFile::encodeName(media);

    BenchMainWindow window;
    window.show();
    window.workspace().openLocalPaths(
        {std::string{encoded.constData(), static_cast<std::size_t>(encoded.size())}});
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QVERIFY(tabs != nullptr);
    QTRY_COMPARE(tabs->count(), 1);

    // The saved settings reach the engine without the user touching anything.
    // A window that only sends them when a menu is used leaves the first
    // track playing with no gain applied, which is what "toggling it off and
    // on fixes it" means.
    QTRY_COMPARE_WITH_TIMEOUT((*player)->state().replay_gain_mode, audio::ReplayGainMode::album,
                              5'000);

    // Changed on the engine by another client: the window takes it, rather
    // than showing -- and one day sending back -- its own old setting.
    auto other = protocol::Client::connect(
        protocol::Endpoint{.socket = socket.string(), .host = {}, .port = 0, .token = {}});
    QVERIFY(other.has_value());
    QVERIFY((*other)
                ->call("playback.set_replay_gain", protocol::Json{{"mode", "track"},
                                                                  {"preamp_with_gain_db", 0.0},
                                                                  {"preamp_without_gain_db", 0.0}})
                .has_value());
    auto* track_gain = window.findChild<QAction*>(QStringLiteral("action-local-replaygain-track"));
    QVERIFY(track_gain != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(track_gain->isChecked(), 5'000);
    QCOMPARE(QSettings{}.value(QStringLiteral("playback/local-replaygain")).toString(),
             QStringLiteral("track"));

    // Another window, its own setting album, connects while the
    // engine plays without gain -- as another client set it, the phone,
    // say. It shows that; it sends nothing of its own on connecting.
    QVERIFY((*other)
                ->call("playback.set_replay_gain", protocol::Json{{"mode", "off"},
                                                                  {"preamp_with_gain_db", 0.0},
                                                                  {"preamp_without_gain_db", 0.0}})
                .has_value());
    QSettings{}.setValue(QStringLiteral("playback/local-replaygain"), QStringLiteral("album"));
    {
        BenchMainWindow second;
        second.show();
        auto* shown_off = second.findChild<QAction*>(QStringLiteral("action-local-replaygain-off"));
        QVERIFY(shown_off != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(shown_off->isChecked(), 5'000);
        QTest::qWait(500);
        QCOMPARE((*player)->state().replay_gain_mode, audio::ReplayGainMode::off);
    }
    (*other)->close();

    watcher.stop();
    (*server)->stop();
}

// The engine keeps playing what it was handed. An edit to the list that is
// playing has to reach it, or a track removed here still plays.
void EnginePlaybackTest::editingThePlayingListReachesTheEngine() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    std::vector<std::string> raw_paths;
    for (const auto* name : {"one.flac", "two.flac", "three.flac"}) {
        const auto media = directory.filePath(QString::fromLatin1(name));
        QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), media));
        const auto encoded = QFile::encodeName(media);
        raw_paths.emplace_back(encoded.constData(), static_cast<std::size_t>(encoded.size()));
    }

    const std::filesystem::path socket{
        (directory.path() + QStringLiteral("/engine.sock")).toStdString()};
    auto player = engine::Player::create();
    QVERIFY(player.has_value());
    RecordingEngine recorder{**player};
    auto server = engine::Server::listen(socket, recorder.dispatcher());
    QVERIFY(server.has_value());
    (*server)->start();
    QSettings{}.setValue(QLatin1String(SettingsDialog::library_local_engine_socket_key),
                         QString::fromStdString(socket.string()));

    BenchMainWindow window;
    window.show();
    window.workspace().openLocalPaths(raw_paths);
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QVERIFY(tabs != nullptr);
    QTRY_COMPARE(tabs->count(), 1);
    auto* view = qobject_cast<QTableView*>(tabs->currentWidget());
    QVERIFY(view != nullptr);
    auto* model = qobject_cast<LocalListModel*>(view->model());
    QVERIFY(model != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(model->rowCount(), 3, 5'000);

    emit view->doubleClicked(model->index(0, 0));
    QTRY_COMPARE_WITH_TIMEOUT((*player)->queue().size(), std::size_t{3}, 5'000);

    // Removed the way a user removes it, so the path under test is the one
    // the application takes rather than the model's own.
    const auto dropped = model->rows().at(2).entry_id;
    view->selectionModel()->select(model->index(2, 0),
                                   QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    auto* remove = window.findChild<QAction*>(QStringLiteral("action-remove-selected-tracks"));
    QVERIFY(remove != nullptr);
    QTRY_VERIFY(remove->isEnabled());
    remove->trigger();
    QTRY_COMPARE(model->rowCount(), 2);

    QTRY_COMPARE_WITH_TIMEOUT((*player)->queue().size(), std::size_t{2}, 5'000);
    const auto held = (*player)->queue();
    QVERIFY2(std::none_of(held.begin(), held.end(),
                          [&dropped](const auto& entry) { return entry.entry_id == dropped; }),
             "the engine still holds a track that was removed from the list");

    (*server)->stop();
}

// Replaced by another client with a list just as long -- a picker's
// "replace and play" -- the window shows the new one: the size alone says
// nothing changed.
void EnginePlaybackTest::aSameSizeReplacementElsewhereReachesTheList() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    std::vector<std::string> raw_paths;
    for (const auto* name : {"one.flac", "two.flac", "three.flac", "four.flac"}) {
        const auto media = directory.filePath(QString::fromLatin1(name));
        QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), media));
        const auto encoded = QFile::encodeName(media);
        raw_paths.emplace_back(encoded.constData(), static_cast<std::size_t>(encoded.size()));
    }

    const std::filesystem::path socket{
        (directory.path() + QStringLiteral("/engine.sock")).toStdString()};
    auto player = engine::Player::create();
    QVERIFY(player.has_value());
    RecordingEngine recorder{**player};
    auto server = engine::Server::listen(socket, recorder.dispatcher());
    QVERIFY(server.has_value());
    (*server)->start();
    QSettings{}.setValue(QLatin1String(SettingsDialog::library_local_engine_socket_key),
                         QString::fromStdString(socket.string()));

    BenchMainWindow window;
    window.show();
    window.workspace().openLocalPaths({raw_paths[0], raw_paths[1]});
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QVERIFY(tabs != nullptr);
    QTRY_COMPARE(tabs->count(), 1);
    auto* view = qobject_cast<QTableView*>(tabs->currentWidget());
    QVERIFY(view != nullptr);
    auto* model = qobject_cast<LocalListModel*>(view->model());
    QVERIFY(model != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(model->rowCount(), 2, 5'000);
    emit view->doubleClicked(model->index(0, 0));
    QTRY_COMPARE_WITH_TIMEOUT((*player)->queue().size(), std::size_t{2}, 5'000);

    engine::QueueEntry third;
    third.source.raw_path = raw_paths[2];
    engine::QueueEntry fourth;
    fourth.source.raw_path = raw_paths[3];
    (*player)->replace_queue({third, fourth});
    (*server)->sink()(
        protocol::Event{.name = "playback.changed", .data = engine::to_json((*player)->state())});

    auto& workspace = window.workspace();
    QTRY_COMPARE_WITH_TIMEOUT(tabs->count(), 2, 10'000);
    auto* temporary = workspace.list_tabs_.back().get();
    QCOMPARE(tabs->currentWidget(), temporary->view);
    QCOMPARE(temporary->model->rowCount(), 2);
    QCOMPARE(temporary->model->rowOfEntry(third.entry_id, -1), 0);
    QCOMPARE(temporary->model->rowOfEntry(fourth.entry_id, -1), 1);
    QCOMPARE(model->rowCount(), 2);
    QCOMPARE(model->rows().front().raw_path, raw_paths[0]);

    // Replacing a temporary queue reuses that tab. Starting the original
    // playlist again retires it, without a discard dialog.
    (*player)->replace_queue({fourth, third});
    (*server)->sink()(
        protocol::Event{.name = "playback.changed", .data = engine::to_json((*player)->state())});
    QTRY_COMPARE(temporary->model->rowOfEntry(fourth.entry_id, -1), 0);
    QCOMPARE(tabs->count(), 2);
    tabs->setCurrentWidget(view);
    emit view->doubleClicked(model->index(0, 0));
    QTRY_COMPARE(tabs->count(), 1);
    QCOMPARE(tabs->currentWidget(), view);

    (*server)->stop();
}

// Consume on one speaker must not delete an entry from the shared playlist.
void EnginePlaybackTest::consumeOnlyDropsTheRowFromTheSpeaker() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    std::vector<std::string> raw_paths;
    for (const auto* name : {"one.flac", "two.flac"}) {
        const auto media = directory.filePath(QString::fromLatin1(name));
        QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-long-flac.b64"), media));
        const auto encoded = QFile::encodeName(media);
        raw_paths.emplace_back(encoded.constData(), static_cast<std::size_t>(encoded.size()));
    }

    const std::filesystem::path socket{
        (directory.path() + QStringLiteral("/engine.sock")).toStdString()};
    auto player = engine::Player::create();
    QVERIFY(player.has_value());
    RecordingEngine recorder{**player};
    auto server = engine::Server::listen(socket, recorder.dispatcher());
    QVERIFY(server.has_value());
    (*server)->start();
    QSettings{}.setValue(QLatin1String(SettingsDialog::library_local_engine_socket_key),
                         QString::fromStdString(socket.string()));

    BenchMainWindow window;
    window.show();
    window.workspace().openLocalPaths(raw_paths);
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QVERIFY(tabs != nullptr);
    QTRY_COMPARE(tabs->count(), 1);
    auto* view = qobject_cast<QTableView*>(tabs->currentWidget());
    QVERIFY(view != nullptr);
    auto* model = qobject_cast<LocalListModel*>(view->model());
    QVERIFY(model != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(model->rowCount(), 2, 5'000);
    const auto first = model->rows().front().entry_id;

    auto* consume = window.findChild<QAction*>(QStringLiteral("action-local-consume"));
    QVERIFY(consume != nullptr);
    consume->trigger();
    QTRY_VERIFY_WITH_TIMEOUT((*player)->modes().consume_active(), 5'000);

    emit view->doubleClicked(model->index(0, 0));
    QTRY_VERIFY_WITH_TIMEOUT((*player)->queue().size() == 2U, 5'000);
    if (!engine_started(*player)) {
        (*server)->stop();
        QSKIP("no audio output here, so nothing is played and nothing is consumed");
    }

    auto* next = window.findChild<QAction*>(QStringLiteral("action-next-track"));
    QVERIFY(next != nullptr);
    QTRY_VERIFY(next->isEnabled());
    next->trigger();

    QTRY_COMPARE_WITH_TIMEOUT(window.workspace().transport_->state().consumed,
                              QString::fromStdString(first.to_string()), 5'000);
    QCOMPARE((*player)->queue().size(), 1U);
    QCOMPARE(model->rowOfEntry(first, -1), 0);
    QCOMPARE(model->rowCount(), 2);

    (*server)->stop();
}

// Up Next has to reach the engine, because the engine decides what follows.
// A panel that only fills a list in this process changes nothing about what
// plays, which is what "hitting next does not play those" means.
void EnginePlaybackTest::upNextDecidesWhatTheEnginePlaysNext() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    std::vector<std::string> raw_paths;
    for (const auto* name : {"first.flac", "second.flac", "third.flac"}) {
        const auto media = directory.filePath(QString::fromLatin1(name));
        QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), media));
        const auto encoded = QFile::encodeName(media);
        raw_paths.emplace_back(encoded.constData(), static_cast<std::size_t>(encoded.size()));
    }

    const std::filesystem::path socket{
        (directory.path() + QStringLiteral("/engine.sock")).toStdString()};
    auto player = engine::Player::create();
    QVERIFY(player.has_value());
    RecordingEngine recorder{**player};
    auto server = engine::Server::listen(socket, recorder.dispatcher());
    QVERIFY(server.has_value());
    (*server)->start();
    QSettings{}.setValue(QLatin1String(SettingsDialog::library_local_engine_socket_key),
                         QString::fromStdString(socket.string()));

    BenchMainWindow window;
    window.show();
    // Two in the playing list, one that never enters it.
    window.workspace().openLocalPaths({raw_paths[0], raw_paths[1]});
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QVERIFY(tabs != nullptr);
    QTRY_COMPARE(tabs->count(), 1);
    auto* view = qobject_cast<QTableView*>(tabs->currentWidget());
    QVERIFY(view != nullptr);
    auto* model = qobject_cast<LocalListModel*>(view->model());
    QVERIFY(model != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(model->rowCount(), 2, 5'000);

    const auto wanted = model->rows().at(1).raw_path;
    emit view->doubleClicked(model->index(0, 0));
    QTRY_VERIFY_WITH_TIMEOUT((*player)->queue().size() == 2U, 5'000);

    // Queue the second row ahead of the order.
    view->selectionModel()->select(model->index(1, 0),
                                   QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    auto* queue_next = window.findChild<QAction*>(QStringLiteral("action-queue-next"));
    QVERIFY(queue_next != nullptr);
    queue_next->trigger();

    // The ask is an occurrence of its own: a new identity for
    // the same track, held by the engine apart from the list.
    QTRY_VERIFY2_WITH_TIMEOUT((*player)->requests().size() == 1U,
                              "the engine was never told about the request", 5'000);
    QCOMPARE((*player)->queue().size(), 2U);

    // And Next honours it rather than walking the list.
    auto* next = window.findChild<QAction*>(QStringLiteral("action-next-track"));
    QVERIFY(next != nullptr);
    QTRY_VERIFY(next->isEnabled());
    next->trigger();
    QTRY_COMPARE_WITH_TIMEOUT((*player)->state().source.raw_path, wanted, 5'000);
    QCOMPARE((*player)->queue().size(), 2U);
    QCOMPARE(model->rowCount(), 2);

    (*server)->stop();
}

// The engine keeps its asks -- across its own restarts, too. Once a window
// stayed quiet about its empty Up Next, and the engine played a track the
// panel did not show. The panel shows what the engine holds -- an
// ask another client made while this window was away is taken, not erased.
void EnginePlaybackTest::aNewWindowShowsTheEnginesSavedAsks() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    std::vector<std::string> raw_paths;
    for (const auto* name : {"first.flac", "second.flac"}) {
        const auto media = directory.filePath(QString::fromLatin1(name));
        QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-long-flac.b64"), media));
        const auto encoded = QFile::encodeName(media);
        raw_paths.emplace_back(encoded.constData(), static_cast<std::size_t>(encoded.size()));
    }

    const std::filesystem::path socket{
        (directory.path() + QStringLiteral("/engine.sock")).toStdString()};
    auto player = engine::Player::create();
    QVERIFY(player.has_value());
    RecordingEngine recorder{**player};
    auto server = engine::Server::listen(socket, recorder.dispatcher());
    QVERIFY(server.has_value());
    (*server)->start();
    QSettings{}.setValue(QLatin1String(SettingsDialog::library_local_engine_socket_key),
                         QString::fromStdString(socket.string()));

    {
        BenchMainWindow window;
        window.show();
        window.workspace().openLocalPaths(raw_paths);
        auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
        QVERIFY(tabs != nullptr);
        QTRY_COMPARE(tabs->count(), 1);
        auto* view = qobject_cast<QTableView*>(tabs->currentWidget());
        QVERIFY(view != nullptr);
        auto* model = qobject_cast<LocalListModel*>(view->model());
        QVERIFY(model != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(model->rowCount(), 2, 5'000);
        emit view->doubleClicked(model->index(0, 0));
        QTRY_VERIFY_WITH_TIMEOUT((*player)->queue().size() == 2U, 5'000);
        view->selectionModel()->select(model->index(1, 0), QItemSelectionModel::ClearAndSelect |
                                                               QItemSelectionModel::Rows);
        auto* queue_next = window.findChild<QAction*>(QStringLiteral("action-queue-next"));
        QVERIFY(queue_next != nullptr);
        queue_next->trigger();
        QTRY_VERIFY_WITH_TIMEOUT((*player)->requests().size() == 1U, 5'000);
        QTest::qWait(500);
    }
    // Emptied where this engine was not told: what the next window restores
    // is an empty Up Next, while the engine still holds the ask.
    QSettings{}.remove(QStringLiteral("playback/up-next/v1"));
    QCOMPARE((*player)->requests().size(), 1U);

    BenchMainWindow reopened;
    reopened.show();
    // Shown: the count beside the transport says one waits.
    auto* badge = reopened.findChild<QLabel*>(QStringLiteral("bench-up-next-count"));
    QVERIFY(badge != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(badge->text(), QStringLiteral("1"), 10'000);
    QTest::qWait(500);
    QCOMPARE((*player)->requests().size(), 1U);

    (*server)->stop();
}

// The whole point: the engine outlives the window. A window
// that only learns about playback by having started it shows nothing after a
// restart while the music is still going.
void EnginePlaybackTest::aNewWindowAttachesToWhatTheEngineIsPlaying() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto media = directory.filePath(QStringLiteral("played.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-long-flac.b64"), media));
    const auto encoded = QFile::encodeName(media);
    const std::string raw_path{encoded.constData(), static_cast<std::size_t>(encoded.size())};

    const std::filesystem::path socket{
        (directory.path() + QStringLiteral("/engine.sock")).toStdString()};
    auto player = engine::Player::create();
    QVERIFY(player.has_value());
    RecordingEngine recorder{**player};
    auto server = engine::Server::listen(socket, recorder.dispatcher());
    QVERIFY(server.has_value());
    (*server)->start();
    QSettings{}.setValue(QLatin1String(SettingsDialog::library_local_engine_socket_key),
                         QString::fromStdString(socket.string()));

    core::StableId playing;
    {
        BenchMainWindow window;
        window.show();
        window.workspace().openLocalPaths({raw_path});
        auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
        QVERIFY(tabs != nullptr);
        QTRY_COMPARE(tabs->count(), 1);
        auto* view = qobject_cast<QTableView*>(tabs->currentWidget());
        QVERIFY(view != nullptr);
        auto* model = qobject_cast<LocalListModel*>(view->model());
        QVERIFY(model != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(model->rowCount(), 1, 5'000);
        playing = model->rows().front().entry_id;
        emit view->doubleClicked(model->index(0, 0));
        QTRY_VERIFY_WITH_TIMEOUT(!(*player)->queue().empty(), 5'000);
        // The play follows the queue on the same worker, so the queue landing
        // does not mean the engine has started yet.
        if (!engine_started(*player)) {
            (*server)->stop();
            QSKIP("no audio output here, so the engine is not playing anything to attach to");
        }
        // The list has to be on disk for the next window to restore it:
        // closing writes it at once.
        QVERIFY(window.close());
    }

    // The window is gone; the engine is still playing.
    QVERIFY(!(*player)->state().entry.is_nil());

    BenchMainWindow reopened;
    reopened.show();
    auto* tabs = reopened.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QVERIFY(tabs != nullptr);
    // The restored list is anchored to the engine's entry, without inventing a
    // second tab for something already open.
    // The tab holding the engine's entry becomes the current one, because
    // attaching jumps to what is playing. Asserted on the anchor rather than
    // on the status: the fixture is under a second long, so by now the engine
    // has finished it, and "what was playing" is still what the window has to
    // point at.
    const auto anchored = [&reopened, &tabs, &playing] {
        for (auto* view : tabs->findChildren<QTableView*>()) {
            auto* model = qobject_cast<LocalListModel*>(view->model());
            if (model == nullptr || model->rowOfEntry(playing, -1) < 0) {
                continue;
            }
            // The row is marked as the playing occurrence, which only
            // attaching to the engine can do: nothing in a restore knows
            // which entry another process is playing.
            const auto row = model->rowOfEntry(playing, -1);
            return model->index(row, 0).data(ui::track_current_role).toBool() &&
                   tabs->currentWidget() == view &&
                   !reopened.property("trackknife-engine-playback").toString().isEmpty();
        }
        return false;
    };
    QTRY_VERIFY_WITH_TIMEOUT(anchored(), 10'000);

    (*server)->stop();
}

// And when no open list holds it -- the list was deleted, or another client
// queued it -- the queue is the only record of what is playing, so it becomes
// one.
void EnginePlaybackTest::anEngineQueueNoListHoldsBecomesATab() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto media = directory.filePath(QStringLiteral("stranger.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-long-flac.b64"), media));
    const auto encoded = QFile::encodeName(media);
    const std::string raw_path{encoded.constData(), static_cast<std::size_t>(encoded.size())};

    const std::filesystem::path socket{
        (directory.path() + QStringLiteral("/engine.sock")).toStdString()};
    auto player = engine::Player::create();
    QVERIFY(player.has_value());
    RecordingEngine recorder{**player};
    auto server = engine::Server::listen(socket, recorder.dispatcher());
    QVERIFY(server.has_value());
    (*server)->start();
    QSettings{}.setValue(QLatin1String(SettingsDialog::library_local_engine_socket_key),
                         QString::fromStdString(socket.string()));

    engine::QueueEntry queued;
    queued.source.raw_path = raw_path;
    (*player)->replace_queue({queued});
    if (!(*player)->play_entry(queued.entry_id)) {
        (*server)->stop();
        QSKIP("no audio output here, so the engine is not playing anything to attach to");
    }

    BenchMainWindow window;
    window.show();
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QVERIFY(tabs != nullptr);
    const auto listed = [&tabs, &queued] {
        for (auto* view : tabs->findChildren<QTableView*>()) {
            auto* model = qobject_cast<LocalListModel*>(view->model());
            if (model != nullptr && model->rowOfEntry(queued.entry_id, -1) >= 0) {
                return true;
            }
        }
        return false;
    };
    QTRY_VERIFY_WITH_TIMEOUT(listed(), 10'000);

    (*server)->stop();
}

// States reach the window on two threads -- the engine's events, and the
// answers to its commands -- so one made earlier can arrive later. Numbered
// by the engine, the older is dropped: a volume just set never goes back.
void EnginePlaybackTest::anOlderStateIsNotTakenOverANewerOne() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const std::filesystem::path socket{
        (directory.path() + QStringLiteral("/engine.sock")).toStdString()};
    auto player = engine::Player::create_without_audio();
    RecordingEngine recorder{*player};
    auto server = engine::Server::listen(socket, recorder.dispatcher());
    QVERIFY(server.has_value());
    (*server)->start();
    QSettings{}.setValue(QLatin1String(SettingsDialog::library_local_engine_socket_key),
                         QString::fromStdString(socket.string()));

    BenchMainWindow window;
    window.show();
    EnginePlayback* playback = nullptr;
    QTRY_VERIFY((playback = window.findChild<EnginePlayback*>()) != nullptr && playback->active());
    QTRY_VERIFY(playback->state().volume_percent == 100);
    recorder.answerStale(true);
    playback->setVolume(40);
    QTRY_COMPARE(player->state().volume_percent, 40);
    // The forged answer says 99 with a number below any state already taken.
    for (int looked = 0; looked < 50; ++looked) {
        QVERIFY2(playback->state().volume_percent != 99,
                 "an older state was taken over a newer one");
        QTest::qWait(10);
    }
    QVERIFY(playback->state().volume_percent != 99);
    (*server)->stop();
}

// Decided once, on connecting, from engine.info.
void EnginePlaybackTest::anEngineOfAnotherProtocolOrAnOlderLevelIsNotUsed() {
    for (const auto& [protocol, level] :
         {std::pair{2, 0}, std::pair{1, protocol::protocol_level - 1}}) {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const std::filesystem::path socket{
            (directory.path() + QStringLiteral("/engine.sock")).toStdString()};
        auto player = engine::Player::create_without_audio();
        RecordingEngine recorder{*player};
        // Protocol 2, or protocol 1 at a level before this build's.
        recorder.dispatcher().on("engine.info", [protocol, level](const protocol::Json&) {
            return core::Result<protocol::Json>{
                protocol::Json{{"name", "elsewhere"}, {"protocol", protocol}, {"level", level}}};
        });
        auto server = engine::Server::listen(socket, recorder.dispatcher());
        QVERIFY(server.has_value());
        (*server)->start();
        QSettings{}.setValue(QLatin1String(SettingsDialog::library_local_engine_socket_key),
                             QString::fromStdString(socket.string()));

        BenchMainWindow window;
        window.show();
        EnginePlayback* playback = nullptr;
        QTRY_VERIFY((playback = window.findChild<EnginePlayback*>()) != nullptr);
        QSignalSpy said{playback, &EnginePlayback::versionNotice};
        QTRY_VERIFY(said.count() > 0);
        QVERIFY(!playback->active());
        (*server)->stop();
    }
}

} // namespace trackknife::bench

QTEST_MAIN(trackknife::bench::EnginePlaybackTest)
#include "engine_playback_test.moc"
