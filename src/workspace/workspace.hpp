// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "bench/catalogue_source.hpp"
#include "bench/engine_key.hpp"
#include "bench/engine_playback.hpp"
#include "bench/local_list_model.hpp"
#include "bench/local_playback_service.hpp"
#include "bench/output_profile_store.hpp"
#include "bench/remote_engines.hpp"
#include "trackknife/audio/local_playback.hpp"
#include "trackknife/core/cancellation.hpp"
#include "trackknife/core/local_sources.hpp"
#include "trackknife/metadata/lyrics.hpp"
#include "trackknife/persistence/list_edits.hpp"
#include "trackknife/persistence/list_types.hpp"
#include "trackknife/persistence/saved_presets.hpp"
#include "uicommon/track_view_layout.hpp"
#include "workspace/cover_loader.hpp"
#include "workspace/file_work_types.hpp"
#include "workspace/workspace_types.hpp"

#include <QFuture>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QThreadPool>
#include <QTimer>

#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

// A window's widgets, known here only by name: the workspace holds which
// view shows a list and which panel shows a library, never what they are.
class QTableView;

namespace trackknife::discovery {
class Browser;
struct Found;
} // namespace trackknife::discovery

namespace trackknife::operations {
struct MetadataCommitResult;
struct FilePublicationCommitResult;
struct CueReplayGainCommitResult;
struct LoudnessSidecarCommitResult;
} // namespace trackknife::operations

namespace trackknife::bench {

struct PluginPanelLibrary;
struct PluginLibrary;
struct PluginEngine;
class PluginTriggers;
class PresetService;
class SentLedger;
struct TaggerOpening;
struct ConvertDialogItem;
struct ConvertPresetStore;

class LocalLibraryPanel;
class LibraryBrowser;
enum class LocalLibraryAction;
class TabStore;
class WorkspaceView;
class DesktopPresence;
class DesktopNotifier;
class EngineListSync;
struct LocalEngineSharing;
class OutputChoices;
class FileOpening;

// A stored list's rows, as a tab shows them: what was cached with each is
// taken for what the file says until it is read again.
[[nodiscard]] std::vector<LocalTrackRow> rowsOfItems(std::span<const persistence::ListItem> items);

// An unset playback anchor has no document name.
[[nodiscard]] inline QString document_text(const core::StableId& id) {
    return id.is_nil() ? QString{} : QString::fromStdString(id.to_string());
}

// The workspace a window shows -- the engines it reaches, the lists
// open from them, what plays and waits to, and the work under way -- without
// any of the window, so each behaviour is written once, apart from how it is
// drawn.
class Workspace final : public QObject {
    Q_OBJECT

  public:
    explicit Workspace(QObject* parent = nullptr);
    Workspace(const Workspace&) = delete;
    Workspace& operator=(const Workspace&) = delete;
    ~Workspace() override;

    // The window drawing it; set once, before anything is asked.
    void setView(WorkspaceView* view) { view_ = view; }
    [[nodiscard]] WorkspaceView* view() const { return view_; }

    // Kept searches on their way, by library, in the order asked: each
    // library answers its searches in turn.
    std::map<const LibraryBrowser*, std::deque<core::StableId>> pending_searches_;
    std::vector<std::unique_ptr<ListTab>> list_tabs_;
    QHash<QString, QByteArray> restored_track_view_layouts_;
    DesktopNotifier* notifier_{nullptr};
    // What the desktop and Last.fm are told of what plays.
    DesktopPresence* desktop_{nullptr};
    PluginTriggers* triggers_;
    PresetService* preset_service_{nullptr};
    // This computer's first.
    std::vector<std::unique_ptr<EngineLink>> engines_;
    // This window's lists, on the engines that own their files.
    EngineListSync* list_sync_{nullptr};
    std::vector<PendingRelocation> pending_relocations_;
    // The engine the transport follows: the one the playing tab belongs to.
    // One engine plays at a time, so this is also the one that may.
    EnginePlayback* transport_{nullptr};
    // The connection Up Next was filled from, while it holds anything: its
    // asks are files on that engine's machine.
    EngineKey up_next_engine_{EngineKey::local()};
    // The entry the engine last reported. The engine advances its own queue,
    // so without following it the highlighted row would stay on whatever was
    // double-clicked while something else played.
    QString engine_entry_;
    // No answer yet after a reconnection or handover is different from
    // hearing that the engine's queue is empty.
    std::optional<std::vector<core::StableId>> engine_requests_;
    // The ReplayGain mode the playing engine last reported, so a change made
    // on it elsewhere is told from its default and from this window's own.
    std::optional<audio::ReplayGainMode> engine_replay_gain_;
    // The last entry the engine reported consuming, so one drop is mirrored
    // once however often the state is sampled.
    QString engine_consumed_;
    // The queue last pushed to the engine, and the engine revision that
    // produced. Together they answer "is what I am showing what the engine
    // holds, and if not, who changed it".
    // As entries and what each plays (EnginePlayback::queuePrint),
    // so a change is sent as the edits it is; none, not known -- the queue
    // is then sent whole.
    std::optional<std::vector<persistence::ListEntryPrint>> engine_queue_;
    quint64 engine_queue_revision_{0};
    // The engine's Up Next revision last taken; none, not yet --
    // the next state is taken whatever it says.
    std::optional<quint64> engine_requests_revision_;
    // What its queue plays together in Random, as of which revision; none, not
    // yet asked for.
    std::vector<std::vector<core::StableId>> links_;
    std::optional<quint64> links_revision_;
    // A queue read is obsolete after another read, edit or change of player.
    quint64 engine_queue_asked_{0};
    QTimer* persistence_timer_{nullptr};
    // What of its tabs this window keeps -- not the lists.
    std::unique_ptr<TabStore> tab_store_;
    // The tab that was shown when the window last closed.
    std::optional<core::StableId> restored_active_;
    // Files and folders being opened into lists.
    FileOpening* opening_{nullptr};
    // Tabs being described, and those taken up again meanwhile.
    QSet<QString> describing_;
    std::set<std::string> rows_to_read_;
    QSet<QString> describe_again_;
    // Rows whose files changed, described again once the list's
    // describing in flight is done.
    QHash<QString, std::vector<core::StableId>> redescribe_;
    // What reads files here -- covers, folders opened -- stopped on closing.
    core::CancellationSource work_cancellation_;
    // The tabs', Up Next's and the desktop's covers, by album group.
    CoverLoader covers_{100'000};
    std::optional<CrossTabMoveEdit> cross_tab_move_edit_;
    std::vector<EngineInterruption> engine_interruptions_;
    // This computer's move destinations as last loaded, for offering them to
    // an engine elsewhere through its mount.
    std::vector<persistence::SavedDestinationProfile> local_destinations_;
    // Layout hand-overs to engines, one at a time and in order.
    // Ratings read and stored, one at a time.
    QThreadPool catalogue_work_;
    // Paths opened before the asynchronous list restore finishes are queued
    // and flushed into the initial tab once it exists.
    std::vector<std::string> pending_open_paths_;
    bool lists_restored_{false};
    QString local_replaygain_{QStringLiteral("off")};
    double local_rg_preamp_with_{0.0};
    double local_rg_preamp_without_{0.0};
    std::optional<ListTab> detached_playback_;
    // The playback service. The mode actions, transport
    // buttons and up-next view above are its views.
    LocalPlaybackService playback_;
    bool consuming_row_{false};
    // Shows what `engine`'s tabs continue with as it says, and hands it the
    // window's old rules once it has told its own.
    void followContinuations(EngineLink& engine);
    // The rules this window kept before go to `engine`, once.
    // The engines being handed them now.
    // Last explicitly played local list; transport stop does not release it.
    QString active_local_list_id_;

  public:
    // Opens the workspace: this computer's engine connected, the saved lists
    // restored and the remote engines connected; then the window is told.
    void start();
    // The engines, by key; the parts of one, null when absent.
    [[nodiscard]] EngineLink* link(const EngineKey& key) const;

    [[nodiscard]] TaggerOpening taggerServices(std::shared_ptr<engine::RemoteFileWork> work);
    // The engine that does the file work for `engine`'s files, if one does.
    [[nodiscard]] std::shared_ptr<engine::RemoteFileWork> fileWorkOf(const EngineKey& engine) const;
    // The engine link whose file-work connection this is.
    [[nodiscard]] const EngineLink* linkOfWork(const engine::RemoteFileWork* work) const;
    // The rows of a list a file tool reads, one at a time.
    [[nodiscard]] MetadataPropertiesSourceReader
    selectionSourceReader(LocalListModel* model, std::vector<QPersistentModelIndex> rows,
                          std::optional<std::vector<LocalTrackRow>> snapshot = std::nullopt);
    // The rows as the engine is asked to measure their ReplayGain.
    [[nodiscard]] ReplayGainItemReader replayGainItems(LocalListModel* model,
                                                       std::vector<QPersistentModelIndex> rows);
    [[nodiscard]] MetadataApplyObserver metadataApplyObserver();
    // Where in this computer's outbox a library folder's files wait to be
    // sent: a folder for each, made by its engine when the library's
    // folders are known (makeOutboxFolders); nothing until it is.
    [[nodiscard]] std::string outboxFolderName(const std::string& library_root) const;
    [[nodiscard]] std::optional<std::string> outboxFolderOf(const std::string& library_root) const;
    void makeOutboxFolders();
    std::set<std::string> outbox_folders_;
    // Moved into the outbox: sent to the library, and put back where they
    // were when they could not be.
    void sendToLibrary(std::vector<operations::FilePublicationCommitResult> moved,
                       std::shared_ptr<engine::RemoteFileWork> work,
                       std::shared_ptr<SentLedger> ledger);
    // Let go of in the outbox: this computer's lists open here do not name
    // them any more. The engine takes them out of the lists it holds, open or
    // not; one with changes not sent to it yet would bring them back.
    void dropSentRows(const std::vector<std::string>& raw_paths);
    // Naming layouts, and the move destinations of `destinations_of`; with
    // every engine's destinations as places for the manager.
    [[nodiscard]] OutputProfileStore
    buildOutputProfileStore(const EngineKey& destinations_of = EngineKey::local());
    // An engine's folders, listed by it, for choosing one on its
    // machine.
    [[nodiscard]] EngineFolderLister
    engineFolderLister(const std::shared_ptr<engine::RemoteFileWork>& work);
    // What a file tool changed, followed by the lists, the library and the
    // queue.
    bool
    applyCommittedMetadata(const std::vector<const operations::MetadataCommitResult*>& commits);
    // A write's result names the file, not its tags. The list rows
    // at the paths written read them from their engine, in batches, a moment
    // after -- however many files one Apply wrote.
    void readRowsAgain(std::string raw_path);
    void flushRowReads();
    void applyCommittedCueReplayGain(const operations::CueReplayGainCommitResult& result);
    void applyCommittedLoudnessSidecar(const operations::LoudnessSidecarCommitResult& result);
    // A move made elsewhere follows only the tabs of that engine.
    void applyCommittedRelocation(const operations::FilePublicationCommitResult& result,
                                  const EngineKey& only = {});
    bool applyTagsToLists(const LocalListModel::MetadataByPath& updates, bool published);
    // This computer's library, looked up again.
    void refreshLocalLibrary();
    // What the converter is given for rows of a list: a
    // remote tab's files where this computer has them, else fetched from
    // their engine; those it cannot reach are counted, not given.
    struct ConvertOpening {
        std::vector<ConvertDialogItem> items;
        std::size_t unreachable{0U};
    };
    [[nodiscard]] ConvertOpening convertItems(LocalListModel& model, const EngineKey& engine,
                                              std::vector<int> rows);
    [[nodiscard]] OutputProfileStore::Loader convertProfiles();
    [[nodiscard]] ConvertPresetStore convertPresets();
    [[nodiscard]] EnginePlayback* playbackOf(const EngineKey& key) const;
    [[nodiscard]] CatalogueSource* catalogueOf(const EngineKey& key) const;

    // A list continues with an auto queue's tkq-1 rule once
    // it would end. The rules `tab`'s engine can continue it with, by
    // identity and name.
    struct ContinuationChoice {
        QString rule_id;
        QString name;
        // One of the rules that ship.
        bool shipped{false};
    };
    [[nodiscard]] std::vector<ContinuationChoice> continuationChoices(const ListTab& tab) const;
    // The rule `tab` continues with, as its engine keeps it; none, nothing.
    [[nodiscard]] std::optional<EnginePlayback::Continuation>
    continuationOf(const ListTab& tab) const;
    // Continues `tab` with the rule `rule_id`, or with an empty one ends it.
    void setContinuation(const ListTab& tab, const QString& rule_id);
    // An open list, by its document's identity -- or the list that goes on
    // playing after its tab was closed.
    [[nodiscard]] ListTab* tabForDocument(const QString& document_id);
    [[nodiscard]] ListTab* tabForDocument(const core::StableId& document_id);
    // Saves the lists a moment from now.
    void schedulePersist();
    // Saves them now; `wait` until it is done, as at quitting.
    void persistNow(bool wait);

    // The lists. One is added with its rows as its document holds them, and
    // the window is asked to show it; its tags and covers are looked for.
    ListTab* addScratchList(std::string name, const EngineKey& engine, bool select,
                            const QString& list_view = {});
    ListTab* addList(persistence::ListDocument document, bool select);
    // A list with its rows already made from its items -- made off the
    // window's thread, as restoring does.
    struct PreparedList {
        persistence::ListDocument document;
        std::vector<LocalTrackRow> rows;
        // The list view it starts in; empty, the one new lists do.
        QString list_view{};
    };
    ListTab* addList(PreparedList prepared, bool select);
    // The stored lists as rows, for a worker thread: the slow part of a start.
    [[nodiscard]] static std::vector<PreparedList>
    prepareLists(std::vector<persistence::ListDocument> documents);
    // Rows a search found, put in a tab of the engine
    // whose library they are: the current one if it is, else that engine's
    // first, else (for another engine) its own tab; or a new tab, drawn by
    // `list_view` (empty: as new lists are).
    void placeFoundRows(const QString& name, std::vector<LocalTrackRow> rows,
                        LocalLibraryAction action, const EngineKey& engine,
                        const QString& list_view = {});
    // Appends rows into the library engine's current or default tab and starts
    // playing from the first appended row without clearing existing items.
    void playFoundRows(std::vector<LocalTrackRow> rows, const EngineKey& engine);
    // An auto queue's result as a tab of its own, laid out
    // flat as it was shown: to play from (not shown), or as an editable
    // snapshot (shown).
    ListTab* openDynamicResult(const QString& name, std::vector<LocalTrackRow> rows,
                               const EngineKey& engine, bool show);
    // The playing track marked in rows shown outside the lists -- an auto
    // queue's result -- when the list `playback_context` plays, the same
    // occurrence of it; otherwise the first.
    void markPlaying(LocalListModel& model, const QString& playback_context);
    void enqueueLibraryRequests(LibraryBrowser& browser,
                                std::vector<persistence::LibraryEntry> entries, int position);
    // Files of `files_engine` added to the list `id` before `row` (-1: the
    // end), as that list's engine sees them.
    void addDroppedPaths(const QString& id, const EngineKey& files_engine,
                         std::vector<std::string> paths, int row = -1);
    // An imported playlist, as a new saved list of this computer's.
    void addImportedList(std::vector<LocalTrackRow> rows, const QString& name);
    // Melody's presets database copied to `path`, the settings to
    // `path`.settings.ini and the tabs' rows to `path`.tabs; said when done.
    void backupWorkspace(const QString& path);
    // The lists as the workspace starts: those saved, or one to begin with.
    void restoreLists(std::vector<PreparedList> documents);
    // The tabs as this window keeps them, each from its cache --
    // or, its cache gone, empty until its engine answers.
    void restoreFromTabStore();
    void connectPlaybackNotices(EnginePlayback& playback);
    [[nodiscard]] std::string fallbackOutput() const;
    // What a start does once the lists are restored.
    void restoredWorkspace(const QString& error);
    // One list as it is stored, with its items; and without them.
    [[nodiscard]] persistence::ListDocument documentOf(const ListTab& tab) const;
    // A tab's entries as its engine stores them -- with what a
    // queue entry needs that the engine cannot read, so the list plays by
    // reference.
    [[nodiscard]] static std::vector<persistence::EngineListItem> engineItemsOf(const ListTab& tab);
    [[nodiscard]] static persistence::ListDocument headerOf(const ListTab& tab);
    [[nodiscard]] static ListTab::Saved savedStateOf(const ListTab& tab);
    // Every list for a save: with items where they changed since the last.
    [[nodiscard]] std::vector<persistence::ListDocumentWrite> collectWrites();
    [[nodiscard]] std::vector<persistence::TrackViewPreset> collectTrackViewLayouts();
    // A presentation's columns as a new list shows them: its shipped list
    // view's.
    [[nodiscard]] static ui::TrackViewLayout defaultTrackViewLayout(
        ui::TrackViewPresentation presentation = ui::TrackViewPresentation::albums_side_artwork);
    // A list view's columns, in its order and shown as it shows them, at the
    // widths `kept` has for them -- else their own. `arranged`: in the order
    // of `kept` and shown as it says, a column it does not know at the end.
    [[nodiscard]] static ui::TrackViewLayout
    trackViewLayoutFor(const lists::ListView& view,
                       const std::vector<ui::TrackViewColumnLayout>& kept = {},
                       bool arranged = false);
    // The columns a list was saved with, or the default when there are none
    // -- or they cannot be read, when what was saved is kept and not
    // overwritten.
    // A new list's layout: the view chosen for new lists.
    [[nodiscard]] static ui::TrackViewLayout newListTrackViewLayout();
    [[nodiscard]] ui::TrackViewLayout restoredTrackViewLayout(ListTab& tab);
    // Another client's version of a list open here. A row that is
    // the same entry of the same file keeps what is already known of it.
    void adoptEngineList(const persistence::ListDocument& document);
    // The open lists of one engine, in the order shown, by id and name.
    [[nodiscard]] std::vector<std::pair<QString, QString>>
    listTargets(const EngineKey& engine) const;
    // A playlist's contents in a tab of their own, and then whatever is to be
    // done with it. The tab already opened from it is shown instead, brought
    // up to date where only the playlist has changed since.
    void openPlaylist(const EngineKey& key, const QString& id,
                      std::function<void(ListTab&)> then = {});
    [[nodiscard]] ListTab* tabOfPlaylist(const EngineKey& key, const QString& id);
    // A playlist was renamed or deleted: tabs opened from it follow the name,
    // or are of no playlist any more.
    void playlistRenamed(const EngineKey& key, const QString& id, const QString& name,
                         quint64 revision);
    void playlistDeleted(const EngineKey& key, const QString& id);
    // Files on this computer into a local list: the one shown when it is
    // one, else the first there is, else a new one.
    void openLocalPaths(std::vector<std::string> raw_paths);
    // Files and folders on this computer into this computer's
    // list of that name -- a new one when there is none -- shown. False
    // while the lists are still being restored.
    bool openLocalPathsInList(const QString& name, std::vector<std::string> raw_paths);
    // A list closed: gone, unless it is the one playing with Up Next still
    // waiting, which plays on detached; never none at all.
    // Closing an engine's last list opens an empty one in its place.
    void closeList(ListTab& tab);
    [[nodiscard]] bool isLastOfEngine(const ListTab& tab) const;

    // A named list made, shown and saved; none without a name.
    ListTab* createList(const QString& name, const EngineKey& engine);
    // A copy of a list: "<name> copy", unpinned, modified, laid out alike.
    ListTab* duplicateList(const ListTab& tab);
    void togglePinned(ListTab& tab);
    // The tab written as the playlist `name`: over the one named by
    // `playlist`, or as a new one when that is nil. `revision` is what it is
    // to be at still; none, it is written over whatever it holds. `done` is
    // told what kept it from being saved, if anything did.
    void savePlaylist(ListTab& tab, const core::StableId& playlist, const QString& name,
                      std::optional<std::uint64_t> revision,
                      std::function<void(const std::optional<core::Error>&)> done);
    void renameList(ListTab& tab, const QString& name);

    // Edits. An edit made here is saved, and -- to the list playing -- told
    // to its engine, whose queue it is. A change the engine made is saved and
    // never sent back.
    void markTabDirty(ListTab& tab);
    // Rows taken out of a list, as one step to undo.
    void removeRows(ListTab& tab, std::vector<int> rows);
    void takeEngineChange(ListTab& tab);
    // Something of a tab its engine is to hear of, which Save has no say in.
    void sendTab(ListTab& tab);
    // The list playback was last started from.
    void setActiveLocalList(const QString& id);
    // Rows of one list into another -- moved or copied -- as the target's
    // engine sees their files; a move between two lists undoes as one step.
    bool transferRows(ListTab* source_tab, LocalListModel* source_model, const EngineKey& from,
                      bool dynamic, std::vector<int> rows, const QString& target_id, bool move,
                      int insertion_row);
    // The rows into a new list named `name`, of the same engine; the list,
    // or null when nothing went.
    ListTab* transferRowsToNewList(ListTab* source_tab, LocalListModel* source_model,
                                   const EngineKey& from, bool dynamic, std::vector<int> rows,
                                   bool move, const QString& name);
    [[nodiscard]] bool canReplayCrossTabMove(bool undo);
    // A list's last edit undone, or redone -- a move between two lists as
    // one step. False when there was none.
    bool replayListEdit(ListTab* tab, bool undo);
    struct HistoryTexts {
        QString undo;
        QString redo;
        bool can_undo{false};
        bool can_redo{false};
        bool editable{false};
    };
    [[nodiscard]] HistoryTexts historyTexts(const ListTab* tab);
    bool replayCrossTabMove(bool undo);

    // Tracks of one engine dropped on another's list: a list holds its
    // engine's tracks only, and a message says how many were left out.
    void leftOutOfAnotherEngine(std::size_t count, const EngineKey& from, const EngineKey& into);
    // How an engine is named to the user: "this computer", or its name.
    [[nodiscard]] QString engineName(const EngineKey& engine) const;
    // This computer's engine and its parts.
    [[nodiscard]] EngineLink& localEngine() const { return *engines_.front(); }
    [[nodiscard]] CatalogueSource* localCatalogue() const { return localEngine().catalogue.get(); }
    [[nodiscard]] EnginePlayback* localPlayback() const { return localEngine().playback; }
    // This computer's engine outlives the window, so a rebuilt or
    // updated one keeps running the old program until it is restarted --
    // done here, at once when nothing plays, else when playback stops. Asked
    // and done on a worker, one at a time: asked again while it runs, it
    // is not started twice.
    void renewOutdatedLocalEngine();
    // What the engine was found to be owed, acted on.
    void renewLocalEngine(bool hand_over, bool outdated);
    bool engine_renewal_pending_{false};
    bool engine_renewal_running_{false};
    // Quitting: no engine is to be started again, and this computer's stops.
    void retireEngines();
    // The link a connection belongs to; null for none of the workspace's.
    [[nodiscard]] EngineLink* linkOf(const EnginePlayback* playback) const;
    // An engine's own list: its first, or an empty one made for it.
    [[nodiscard]] ListTab* engineTab(EngineLink& engine);
    ListTab* playingTab(const EngineKey& engine);
    [[nodiscard]] ListTab* remoteQueueTab();
    [[nodiscard]] EngineLink* remoteEngine() const {
        for (const auto& engine : engines_) {
            if (!engine->key.isLocal()) {
                return engine.get();
            }
        }
        return nullptr;
    }

    // The engines connected: this computer's first, as the workspace
    // starts; then each engine elsewhere in Settings.
    void connectLocalEngine();
    void connectRemoteEngine(const RemoteEngineSetting& setting);
    // Settings changed: engines no longer listed let go, new ones connected.
    void syncRemoteEngines();
    // Engines announcing themselves on the network, watched from now on
    // (the application's, not a test's); each that takes this computer's
    // password is added, unless Settings removed it.
    void findEngines();
    void enginesFound(const std::vector<discovery::Found>& found);
    void addFoundEngine(const RemoteEngineSetting& setting);
    std::unique_ptr<discovery::Browser> engine_finder_;
    std::vector<discovery::Found> found_engines_;
    // Asked already, by id, with the password as it is.
    std::set<QString> engines_tried_;
    bool finding_again_{false};
    // Settings were saved: the engines, this computer's engine (restarted
    // when how it is shared changed from `before`) and playback follow.
    void settingsSaved(const LocalEngineSharing& before);
    void disconnectEngine(const EngineKey& key);
    // A remote's placeholder key replaced by the id it gave.
    void adoptEngineIdentity(EngineLink& engine);
    // Ratings, read from and stored on the engine whose library
    // holds the tracks, by their hashes; album ratings by the album's. All
    // of them asked again, or those of rows not yet asked for: a rating
    // stored since is told by its engine.
    void refreshRatings();
    void refreshNewRatings();
    // Ratings that may have changed without their engine telling: asked
    // again when next wanted.
    void forgetRatings(const EngineKey& engine, const std::vector<std::string>& raw_paths,
                       bool everything);
    [[nodiscard]] bool canRate(const EngineKey& engine) const;
    void rate(const EngineKey& engine, const QStringList& hashes, bool album, unsigned rating);
    // A rating an engine stored, shown in its lists.
    void adoptEngineRating(const EngineKey& engine, const QString& hash, unsigned rating);
    // What changed in an engine's library, followed by what shows it.
    // A listen the engine recorded: its lists' play counts of
    // the file are asked for again.
    void adoptListen(const EngineKey& engine, const std::string& raw_path);
    // The listening history and technicals a list's view reads and its rows
    // came without, asked of its engine -- a tab's, or one drawn from its rows elsewhere (the view
    // editor's).
    void loadListFacts(ListTab& tab);
    void loadListFacts(LocalListModel& model, const EngineKey& engine);
    void loadListTechnicals(LocalListModel& model, const EngineKey& engine);
    void adoptLibraryChange(const EngineKey& engine, const std::vector<std::string>& paths,
                            const std::vector<std::string>& albums, bool everything);
    // A list's rows whose files are not there, asked of its engine
    // -- every row, soon (rows came), or those at `paths` now.
    void scheduleMissingCheck(const QString& document_id);
    void checkMissing(const QString& document_id, std::vector<std::string> paths);
    QSet<QString> missing_pending_;
    bool missing_scheduled_{false};
    // Whether an engine does the file tools' work, asked each time
    // it connects; one that does is handed this workspace's naming layouts.
    void watchFileWork(EngineLink& link);
    // A friend arriving in, or leaving, the room an engine is in,
    // said.
    void watchTogether(EngineLink& link);
    // A file moved here, told to every engine's lists; kept in
    // Settings until each has taken it.
    void queueEngineRelocation(const std::string& from, const std::string& to);
    void storePendingRelocations() const;
    void loadPendingRelocations();
    void flushEngineRelocations();

    // Playback: the engine owns the queue, the modes,
    // the order and up-next; the workspace says what to play and follows
    // what it does.
    // True while the engine followed is connected; nothing plays otherwise.
    [[nodiscard]] bool playingOnEngine() const;
    void playRow(ListTab& tab, int row);
    void togglePlayPause();
    void seekToMs(qint64 position_ms);
    // The modes and ReplayGain, saved, and told to the engine.
    void saveLocalPlaybackModes();
    void loadLocalPlaybackModes();
    // The ReplayGain mode this window's setting means now ("auto" follows
    // shuffle), and that mode given to every engine it reaches.
    [[nodiscard]] audio::ReplayGainMode resolvedReplayGain() const;
    void syncReplayGain();
    void applyLocalPlaybackModes();
    // Makes `playback` the one followed, stopping the other when
    // `stop_other`: one engine plays at a time.
    void followPlayback(EnginePlayback* playback, bool stop_other = true);
    // Another client started the engine not followed: followed now.
    void followIfStartedElsewhere(EnginePlayback* playback);
    void resetPlaybackTracking();
    void adoptLinks();
    void showLinks(std::vector<std::vector<core::StableId>> groups);
    void rememberEngineState(EnginePlayback* playback);
    // Adopts whatever the engine is already playing -- after a restart of
    // the window, the music is still going.
    void reattachToEngine();
    void attachSharedList(const QString& id, bool reveal);
    void activatePlayingList(ListTab& tab);
    void adoptEngineRow(ListTab& tab, int row, const core::StableId& entry, bool jump);
    // The engine's queue and the playing list kept in step, both ways; and
    // Up Next stated to it.
    void syncEngineQueue();
    void syncEngineRequests(bool files_moved = false);
    void requestsChanged();
    void adoptEngineQueue(bool jump = false);
    // Up Next as the playing engine holds it, taken as this
    // window's -- what another client added, reordered or cleared shows.
    void adoptEngineRequests();
    // Playback goes to another engine: what waits on this one is not shown.
    void leaveEngineRequests();
    void adoptEngineQueue(std::vector<LocalTrackRow> held, bool jump);
    void mergeQueueRows(ListTab& tab, std::vector<LocalTrackRow> rows);
    // The playing entry's row in `tab`, or -1.
    [[nodiscard]] int resolvePlaybackRow(const ListTab* tab) const;
    // The row for an entry the engine plays, wherever it is held.
    [[nodiscard]] const LocalTrackRow* playingRow(const QString& entry);
    // Where playingRow() last found its entry in the list played from:
    // looked at first, as the transport asks several times each refresh. An
    // entry is in a list once, so a row there that is still it is the row.
    struct PlayingRowHint {
        core::StableId entry;
        core::StableId document;
        std::size_t row{0U};
    };
    std::optional<PlayingRowHint> playing_row_hint_;

    // Up Next: asks, played before the list goes on. They are one engine's
    // files at a time, each an occurrence of its own.
    void enqueueLocalRequests(std::vector<LocalTrackRow> rows, int position = -1,
                              const EngineKey& engine = EngineKey::local());
    void clearUpNext();
    void editUpNext(std::uint64_t displayed, audio::RequestEdit action,
                    const std::vector<bool>& selected, int destination = -1);
    // An ask played now, before the others; all of them dropped and the
    // list gone back to.
    void playUpNextRow(int row);
    // Up Next's last edit taken back.
    void undoUpNext();
    void returnToList();
    // What things are called, as every window says it (workspace_texts.cpp).
    [[nodiscard]] QString emptyListTitle(const EngineKey& engine) const;
    [[nodiscard]] QString emptyListHint(const EngineKey& engine) const;
    struct TabChrome {
        QString text;
        QString tooltip;
        QString accessible_name;
        // The list playback was last started from: a dot on its tab.
        bool playing{false};
        // The rule it continues with; empty, none.
        QString continues;
    };
    [[nodiscard]] TabChrome tabChrome(const ListTab& tab) const;
    // What stands before an engine's lists, as tabs or in Playlists: where
    // their files are.
    [[nodiscard]] QString tabGroup(const EngineKey& engine) const;
    // Whether `engine` holds the library (Settings › Engines).
    [[nodiscard]] bool holdsLibrary(const EngineKey& engine) const;
    // The engine holding the library when it is not this
    // computer's; nothing otherwise.
    [[nodiscard]] const EngineLink* libraryElsewhere() const;
    // The engine holding the library, this computer's or another: what
    // Search and the auto queues search.
    [[nodiscard]] EngineKey libraryKey() const;
    struct Summary {
        QString text;
        QString tooltip;
    };
    // The selected `rows` of a list, as the status bar says them.
    [[nodiscard]] Summary selectionSummary(const ListTab* tab, const std::vector<int>& rows) const;
    struct UpNextHeading {
        QString status;
        QString status_tooltip;
        QString back;
        QString back_tooltip;
        bool back_enabled{false};
        bool can_undo{false};
    };
    [[nodiscard]] UpNextHeading upNextHeading() const;
    struct ModeTexts {
        ModeText repeat;
        ModeText random;
        ModeText album_random;
        ModeText single;
        ModeText consume;
        QString replaygain;
        QString replaygain_tooltip;
        bool replaygain_active{false};
    };
    [[nodiscard]] ModeTexts modeTexts() const;
    // ReplayGain's modes, by label and the value saved and sent.
    [[nodiscard]] static std::vector<std::pair<QString, QString>> replayGainModes();

    // The transport and the modes, as the controls ask for them; nothing
    // when no engine is followed.
    void previous();
    void next();
    void stop();
    // Whether the engine that plays is on this list, paused included.
    [[nodiscard]] bool playsFrom(const ListTab& tab) const;
    // Whether the engine's queue is this list's, playing or stopped.
    [[nodiscard]] bool isQueue(const ListTab& tab) const;
    // Entries of the queue Random plays one after another, or no longer.
    void linkTracks(ListTab& tab, std::vector<core::StableId> entries, bool linked);
    // Stops it and empties its queue when that is this list: a queue left
    // would open the list again at the next connection.
    void endQueueOf(const ListTab& tab);
    void setVolume(int percent);
    void setRepeat(bool on);
    void setRandom(bool on);
    void setAlbumRandom(bool on);
    void cycleSingle();
    void cycleConsume();
    void setReplayGain(const QString& mode);

    // What the engine followed reports, taken in: modes it changed, rows it
    // consumed, the Up Next ask it started, a queue changed elsewhere.
    void followEngineState(const EnginePlayback::State& state);
    // What plays, as the header says it. No title for the window means the
    // plain one; no cover entry, no cover.
    struct NowPlaying {
        QString title;
        QString context;
        QString tooltip;
        QString window_title{QStringLiteral("Melody")};
        QString cover_entry;
        // What plays, to rate from the header: its rating and key on the
        // engine of the list it plays from -- where the row's Rate stores
        // it. No key: not in a library, nothing to rate.
        QString rating_hash;
        EngineKey rating_engine;
        unsigned rating{0U};
    };
    [[nodiscard]] NowPlaying nowPlaying(const EnginePlayback::State& state);
    // The lyrics of what plays, asked of the engine that plays it
    // on a worker. Nullopt when nothing plays on an engine.
    using LyricsAnswer = core::Result<std::optional<metadata::Lyrics>>;
    [[nodiscard]] std::optional<QFuture<LyricsAnswer>>
    lyricsOfPlaying(const EnginePlayback::State& state);
    [[nodiscard]] PluginEngine pluginEngine(const EngineLink& source) const;
    [[nodiscard]] PluginLibrary pluginLibrary(const EngineKey& engine) const;
    // What a panel is told of the library, read on a worker: the playing
    // file's tags, from the engine that plays it -- none where it does not
    // have the file -- and, asked for, the tracks of its artist's albums
    // from the library's engine, whichever plays: by the artist the tags
    // name, else `artist`. Nullopt when nothing plays on an engine.
    [[nodiscard]] std::optional<QFuture<PluginPanelLibrary>>
    pluginLibraryOf(const std::string& raw_path, const std::string& artist, bool artist_albums);
    // Settings changed: the buffer and ReplayGain preamps told to the engine.
    void reloadPlaybackPreferences();
    // Where it sounds, and with how much buffer.
    std::unique_ptr<OutputChoices> outputs_;

    // A library's requests handled: its entries into lists and Up Next,
    // searches kept as lists, ratings read again when it stores one.
    void attachLibrary(LibraryBrowser* browser);
    // `name`, for a new list: what it is called, else after its entries.
    void libraryAction(LibraryBrowser& browser, std::vector<persistence::LibraryEntry> entries,
                       LocalLibraryAction action, const QString& name = {});
    void libraryAddToList(LibraryBrowser& browser, std::vector<persistence::LibraryEntry> entries,
                          const QString& id);
    // Enter keeps a search as a tab, opened at once and filled
    // when the results come -- or saying there were none.
    void librarySearchStarted(LibraryBrowser& browser, const QString& query);
    void librarySearchFailed(LibraryBrowser& browser, const QString& why);
    void librarySearchCommitted(LibraryBrowser& browser, const QString& query,
                                std::vector<LocalTrackRow> rows);
    [[nodiscard]] int insertionForNext(const ListTab& target);

    // A list's rows that are bare paths, filled in by the engine the tab is
    // of: probed for their tags a batch at a time, from its index or the file.
    void enqueueUnprobedRows(ListTab& tab);
    // Rows of an engine's list the engine's library can describe,
    // filled in from it a part at a time, top first.
    void describeEngineRows(ListTab& tab);
    void describeEngineEntries(ListTab& tab, std::vector<core::StableId> entries);
    void describeEngineRowsFrom(const QString& document_id, std::vector<core::StableId> entries,
                                std::size_t from);
    // Rows from paths a remote engine gave -- a drag from its library --
    // without looking for them on this computer, where they need not be.
    void insertRemotePaths(ListTab& tab, std::vector<std::string> raw_paths, int insertion_row);
    // Covers: asked for each album of a list, once, and cached.
    void syncArtwork(ListTab& tab);
    // An album's cover from the lists or the cache; fetched when neither has
    // it, arriving later through the same path as a list's.
    [[nodiscard]] QImage coverFor(const LocalTrackRow& track, const EngineKey& engine);
    void invalidateArtwork(const std::string& raw_path);
    // The covers of these files' albums asked again: they were written.
    void invalidateArtwork(const std::set<std::string>& raw_paths);

  private:
    void coverLoaded(const QString& key, const QImage& image);

    WorkspaceView* view_{nullptr};
};

} // namespace trackknife::bench
