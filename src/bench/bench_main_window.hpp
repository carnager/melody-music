// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "bench/catalogue_source.hpp"
#include "bench/engine_key.hpp"
#include "bench/engine_list_sync.hpp"
#include "bench/engine_playback.hpp"
#include "bench/lastfm_service.hpp"
#include "bench/local_list_model.hpp"
#include "bench/local_playback_service.hpp"
#include "bench/metadata_properties_dialog.hpp"
#include "bench/musicbrainz_identify_dialog.hpp"
#include "bench/remote_engines.hpp"
#include "bench/settings_dialog.hpp"
#include "trackknife/audio/playback_anchors.hpp"
#include "trackknife/audio/playback_modes.hpp"
#include "trackknife/audio/playback_order.hpp"
#include "trackknife/audio/request_queue.hpp"
#include "trackknife/core/cancellation.hpp"
#include "trackknife/core/local_sources.hpp"
#include "trackknife/engine/remote_file_work.hpp"
#include "trackknife/metadata/lyrics.hpp"
#include "trackknife/operations/cue_replay_gain_apply.hpp"
#include "trackknife/operations/file_publication.hpp"
#include "trackknife/operations/loudness_sidecar_apply.hpp"
#include "trackknife/operations/metadata_commit.hpp"
#include "trackknife/persistence/list_types.hpp"
#include "trackknife/persistence/saved_presets.hpp"
#include "uicommon/track_view_layout.hpp"
#include "workspace/convert_job.hpp"
#include "workspace/plugin_host.hpp"
#include "workspace/plugins.hpp"
#include "workspace/workspace_types.hpp"
#include "workspace/workspace_view.hpp"

#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QHash>
#include <QImage>
#include <QMainWindow>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QThreadPool>
#include <QUrl>

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

class QActionGroup;
class QDialog;
class QDockWidget;
class QDropEvent;
class QLabel;
class QPushButton;
class QStyledItemDelegate;
class QListWidget;
class QLineEdit;
class QMenu;
class QPoint;
class QResizeEvent;
class QSlider;
class QSplitter;
class QStackedWidget;
class QTabBar;
class QTabWidget;
class QAbstractItemView;
class QTableView;
class QTreeWidget;
class QTimer;
class QToolButton;
class QTreeView;
class QVBoxLayout;

namespace trackknife::audio {} // namespace trackknife::audio

namespace trackknife::ui {
class QueueTableView;
class ListPersistenceService;
class RatingStrip;
} // namespace trackknife::ui

namespace trackknife::query {
struct CompiledTkq;
}

namespace trackknife::ui {
class LocalFilesMimeData;
}

namespace trackknife::bench {

class Workspace;
enum class QuickPickKind;
class ListsCatalog;
class ListsPanel;

class LocalLibraryPanel;
class AnimatedPanelDock;
class PluginPanelView;
class PluginStatusButton;
class PluginPanelWindow;
class MetadataPropertiesDialog;
class SearchDialog;
class DesktopNotifier;
class DesktopMediaSession;
class LyricsPanel;
class TrackListFindBar;
class LocalListEditBar;
class PlaylistTransferBar;

// Trackknife main window: composed Folders/Track Lists panels, configurable
// local working-list views, and one transport over the serialized playback worker
// (promoted to first-class playback).
class BenchMainWindow final : public QMainWindow, public WorkspaceView {
    Q_OBJECT
    // In the window's object tree, so what it holds is found through it.
    std::unique_ptr<Workspace> workspace_;

  public:
    explicit BenchMainWindow(QWidget* parent = nullptr);
    ~BenchMainWindow() override;

    BenchMainWindow(const BenchMainWindow&) = delete;
    BenchMainWindow& operator=(const BenchMainWindow&) = delete;

    // What the window draws: its lists, its engines, what plays.
    [[nodiscard]] Workspace& workspace() const { return *workspace_; }

    void importM3u8Path(std::string raw_path);
    // A melody:// link -- an invite to listen together, opened in
    // a browser. False when it is no melody:// link.
    // `inside`, opened from within Melody -- a panel's button --
    // whose links may also ask a plugin's panel or fill a list; one from a
    // browser may only invite.
    bool openLink(const QString& link, bool inside = false);
    // The same, for QDesktopServices: a melody:// link a panel opens.
    Q_INVOKABLE void openLinkUrl(const QUrl& url) { openLink(url.toString(), true); }
    // QA hook (--open): what to show before a screenshot -- "tagger", the
    // tag editor on every row of the open list; "settings[-page]";
    // "quickpick", the quick add popup.
    void openForScreenshot(const QString& name);
    // The application started, not a test: engines on the network are
    // looked for from now on, and the first start asks how to set up.
    void firstStart();

    // WorkspaceView
    void showMessage(const QString& text, int timeout_ms) override;
    void listAdded(ListTab& tab, bool select) override;
    void showList(ListTab& tab) override;
    [[nodiscard]] ListTab* currentList() override;
    [[nodiscard]] std::vector<ListTab*> listsInOrder() override;
    [[nodiscard]] QObject* modelParent() override;
    [[nodiscard]] int currentRow(const ListTab& tab) override;
    void artworkLoaded(const QString& key) override;
    void metadataCommitted(const std::string& raw_path) override;
    void workspaceRestored(bool restored) override;
    void engineConnected(EngineLink& engine) override;
    void engineAttached(EngineLink& engine) override;
    void engineRekeyed(EngineLink& engine, const EngineKey& from, bool lists_follow) override;
    void engineRemoving(EngineLink& engine) override;
    void engineRemoved() override;
    void libraryChanged() override;
    void albumsAdded(const std::vector<AlbumArrival>& albums) override;
    void enginesSynced() override;
    void engineListsChanged() override { fetchEngineLists(); }
    void engineRatingsChanged(const EngineKey& engine,
                              const QHash<QString, unsigned>& ratings) override;
    void engineInterruptionsChanged(bool reported_now) override;

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    // None: Qt's list of every dock and toolbar, its panel entries greyed --
    // they are not Qt's to close -- and the window's own bars offered to
    // hide. The side panels show together, with Panels.
    QMenu* createPopupMenu() override { return nullptr; }
    void changeEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

  private:
    friend class BenchMainWindowTest;
    // Files dropped on the tab bar: into the tab under them, or into a new
    // one when dropped on empty space.
    bool handleTabFileDrop(QDropEvent* drop, int tab_index);
    bool handleTabTrackDrop(QAbstractItemView* source, QDropEvent* event, const QPoint& position);
    bool handleTrackDropOnTab(QAbstractItemView* source, QDropEvent* drop, int tab_index);

    void buildPlaylistActions(QMenu* file_menu);
    void importPlaylistDialog();
    void exportPlaylistDialog();
    void buildWorkspace();
    void buildTransport();
    void buildUpNext();
    // The Lyrics panel, and what it shows following what plays.
    void buildLyrics();
    void refreshLyrics(const EnginePlayback::State& state);
    void refreshUpNext() override;
    // Queues what was dragged out of a library, with its tags.
    bool enqueueLibraryDrop(const ui::LocalFilesMimeData& files, int position);
    void enqueueUpNext(QTableView* source, bool prepend, int position = -1);
    void addUpNextActions(QMenu* menu, QTableView* source);
    void editUpNextSelection(int operation, int destination = -1);

    void initializePersistence();
    // Another client's version of a list open here, and a save of
    // one that someone else saved first.
    void settleListConflict(const QString& id);
    // The lists of every engine this window reaches, to open one as a tab.
    void showOpenListDialog();
    // This computer's tabs before the remote engine's, always.
    void keepTabGroupsTogether();
    // Where a view's engine stands among this window's: 0 for this computer.
    [[nodiscard]] int engineRank(const QWidget* view) const;
    bool regrouping_tabs_{false};
    // The lists as a pane beside the tracks instead of as a tab
    // bar, by the setting below.
    void buildListsPanel();
    // Asks the engines for their lists again, a moment later.
    void fetchEngineLists();
    // Shows the window's tabs and the engines' lists in the pane, soon.
    void refreshListsPanel();
    void presentListsPanel();
    void showListsMenu(ListsPanel* panel, const QPoint& position);
    bool dropOnPanelList(QDropEvent* drop, const EngineKey& engine, const QString& id);
    void addDroppedPaths(const QString& id, const EngineKey& files_engine,
                         std::vector<std::string> paths);
    QSplitter* track_area_{nullptr};
    // The sources beside the lists, at the width they were left.
    QSplitter* sources_split_{nullptr};
    void placeSources();

    // The library's playlists -- the saved lists of the engine
    // holding it, each a file in its playlist folder -- a source tab, last.
    QWidget* playlists_panel_{nullptr};
    ListsPanel* playlists_view_{nullptr};
    QLabel* playlists_status_{nullptr};
    int playlists_tab_{-1};
    EngineKey playlists_engine_;
    [[nodiscard]] bool playlistsShown() const;
    // Shown, they are asked for again when the library moved to another engine.
    void followLibraryPlaylists();
    ListsCatalog* lists_catalog_{nullptr};
    QTimer* lists_present_timer_{nullptr};
    void backupWorkspace();
    void scheduleWorkspaceRestore();
    // Which parts of the backup at `path` to restore, each one it holds
    // ticked; restoring closes Melody.
    void chooseWorkspaceRestore(const QString& path);
    void refreshActiveContext();
    void addLocalRateMenus(QTableView* view, ListTab* source_tab);
    void addLocalRateMenus(QMenu* menu, QTableView* view);

    void showDynamicPlaylists();
    [[nodiscard]] ListTab* currentListTab();
    // The standalone search dialog, created lazily, one instance.
    void openSearchDialog();
    void showReplayGainDialog();
    bool transferRows(QTableView* source, const QVariantList& rows, const QString& target_id,
                      bool move, int insertion_row);
    bool transferRowsToNewTab(QTableView* source, const QVariantList& rows, bool move,
                              const QString& name);
    void refreshEmptyMessage(ListTab& tab) override;
    void refreshTabChrome(ListTab& tab) override;
    void refreshPlaybackCursor(bool jump = false) override;
    void buildShortcuts();
    // Help: the language references, opened in the browser.
    void buildHelpMenu();
    void showCommandPalette();
    // Ctrl+L: the search field of the library showing -- or, from Folders,
    // of the library the source switch would open.
    void focusLibrarySearch();
    // Ctrl+Shift+A / Ctrl+Shift+T: find an album or a track by words and
    // add, replace or queue it.
    void openQuickPick(QuickPickKind kind);
    QList<QAction*> configurable_shortcuts_;
    QAction* follow_playback_action_{};
    QPointer<QTableView> followed_playback_view_;
    QPersistentModelIndex followed_playback_index_;
    void refreshTabActions();
    void refreshListHistoryActions() override;
    void replayListEdit(bool undo);
    void closeTabAt(int index);
    // Most-recently-visited tabs, newest first, so closing one returns to
    // where you came from rather than to its neighbour.
    QList<QPointer<QWidget>> tab_visit_history_;
    void rememberTabVisit(QWidget* tab);
    [[nodiscard]] QPointer<QWidget> previouslyVisitedTab(QWidget* closed) const;
    void closeCurrentTab();
    void createList();
    void duplicateCurrentTab();
    void toggleCurrentTabPinned();
    void saveCurrentList();
    void renameCurrentList();
    void showTabContextMenu(const QPoint& position);
    void showTrackContextMenu(QTableView* view, const QPoint& position);
    // The enabled plugins' actions, at the end of a context menu --
    // up to `flat_plugin_actions` in it, more in a submenu for each plugin;
    // `run` is given the one chosen.
    static constexpr std::size_t flat_plugin_actions = 3U;
    void addPluginActions(QMenu* menu, std::function<void(const Plugin&, const PluginAction&)> run);
    void runPlugin(const Plugin& plugin, const PluginAction& action,
                   std::vector<PluginTrack> tracks, const EngineKey& engine);
    // The plugin actions of a library's context menu: its entries resolved
    // to their tracks first.
    void addLibraryPluginActions(LocalLibraryPanel* panel, const EngineKey& engine);
    // Each enabled plugin's panels, docks beside Lyrics, toggled
    // in the Playback menu, asked about what plays while open. Built again
    // when Settings are saved.
    struct PluginPanelDock {
        Plugin plugin;
        PluginPanel panel;
        // A side panel's; or a window of its own.
        AnimatedPanelDock* dock{nullptr};
        PluginPanelWindow* window{nullptr};
        // Whichever holds it: hidden or obscured behind another tab, it asks nothing.
        [[nodiscard]] QWidget* holder() const;
        [[nodiscard]] bool active() const;
        bool shown{false};
        PluginPanelView* view{nullptr};
        // The entry last asked about; none, nothing current.
        std::optional<QString> asked;
        // What the run on the way was asked about: shown with its
        // answer, so heading and answer change together.
        QString subject;
        // Its run on the way: deleted, it stops.
        QPointer<QObject> run;
        // What was pressed, told with its next run.
        std::optional<PluginPanelAction> action;
        // Asked again about the same, as its answer said -- at
        // most so many times running -- keeping where it was scrolled to.
        QPointer<QTimer> again;
        int agains{0};
        bool keep_place{false};
        // Its run was told of a press -- its plugin's status
        // entries asked again once it answers.
        bool pressed{false};
        // The artist's albums a provider answered, for the entry
        // they were asked about -- not asked again while it plays.
        QString discography_entry;
        std::optional<QJsonObject> discography;
    };
    std::vector<std::unique_ptr<PluginPanelDock>> plugin_panels_;
    // Workspace's entries opening the panels in windows of their
    // own -- made anew with the panels.
    QPointer<QObject> plugin_window_entries_;
    // The panels showing a listening room, asked again as it
    // changes -- at most twice a second.
    void listeningRoomChanged() override;
    QTimer* room_panels_timer_{nullptr};
    EnginePlayback::State plugin_panel_state_;
    void buildPluginPanels();
    // Whether the side panels show, as Panels left them.
    [[nodiscard]] bool panelsShown() const;
    // The side panels in canonical tab order: Lyrics, then enabled plugin side panels.
    [[nodiscard]] std::vector<AnimatedPanelDock*> sidePanels() const;
    // The side panels open on a side as tabs of one group --
    // after the window opens with those open before, and after the
    // plugins' are made again -- with the last active panel in front.
    void tabOpenSidePanels();
    void arrangeSidePanelTabs();
    // Watch Qt's dock tab bars so dragging a side panel tab persists its order.
    void watchSidePanelTabBars();
    void saveSidePanelOrder();
    bool restoring_panels_{false};
    bool initial_panels_restored_{false};
    void refreshPluginPanels(const EnginePlayback::State& state);
    void askPluginPanel(PluginPanelDock& slot);
    // What a plugin is told of what plays: the track, its length, the
    // engine playing it and that engine's music folders.
    struct PluginPlaying {
        PluginTrack track;
        std::optional<std::int64_t> duration_ms;
        PluginEngine engine;
        std::vector<std::string> music_folders;
    };
    [[nodiscard]] PluginPlaying pluginPlaying(const EnginePlayback::State& state);
    static void notePluginPanelSubject(PluginPanelDock& slot, const PluginTrack& playing);
    // Runs the panel's program on what plays; its answer drawn unless
    // asked again since.
    void runPluginPanelWith(PluginPanelDock& slot, QObject* context, PluginPlaying told,
                            PluginPanelLibrary library = {});
    // Its answer drawn -- or why not -- unless asked again since.
    void showPluginPanelOutcome(PluginPanelDock& slot, QObject* context,
                                const PluginOutcome& outcome);
    // A plugin's panel shown, raised and asked -- told what was
    // pressed, when something was. False when no enabled plugin has it.
    bool showPluginPanel(const QString& plugin, const QString& panel,
                         std::optional<PluginPanelAction> action = std::nullopt);
    // Each enabled plugin's status entries, in the status bar:
    // asked when made, every so often, and after their panel answered a
    // press; shown while they have something to say.
    struct PluginStatusSlot {
        Plugin plugin;
        PluginStatus status;
        PluginStatusButton* button{nullptr};
        QTimer* every{nullptr};
        // Its run on the way: deleted, it stops.
        QPointer<QObject> run;
        // Asked again while it ran: once more after.
        bool again{false};
    };
    std::vector<std::unique_ptr<PluginStatusSlot>> plugin_statuses_;
    QWidget* plugin_statuses_box_{nullptr};
    void buildPluginStatuses();
    // The side panels' tabs show their icons -- Lyrics' and those
    // a plugin's panel names -- drawn in the palette's colours, again when
    // it changes.
    void paintPanelIcons();
    void askPluginStatus(PluginStatusSlot& slot);
    // melody://panel/<plugin>/<panel>?action=…&value=… and
    // melody://list/add?name=…&path=…, opened from within Melody.
    bool openPluginLink(const QUrl& url, bool inside);
    // melody://choose/release: Identify for a plugin's tracks, the release
    // chosen handed back to its panel.
    bool chooseReleaseForPlugin(const QUrl& url, bool inside);
    // Each enabled plugin's triggers -- run on the library's news,
    // every so often, at start, or from Workspace › Run. One run of each at a
    // time; asked again while it runs, it runs once more after.
    struct PluginTriggerRun {
        Plugin plugin;
        PluginTrigger trigger;
        QTimer* every{nullptr};
        QAction* hand{nullptr};
        // Its run on the way: deleted, it stops.
        QPointer<QObject> run;
        std::optional<PluginTrigger::When> again;
        std::vector<AlbumArrival> again_albums;
    };
    std::vector<std::unique_ptr<PluginTriggerRun>> plugin_triggers_;
    // A library changes in bursts -- a scan, a tagger's write: its triggers
    // run once it has been still a while.
    QTimer* library_settle_{nullptr};
    bool triggers_started_{false};
    void buildPluginTriggers();
    void runPluginTriggers(PluginTrigger::When when, const std::vector<AlbumArrival>& albums = {});
    void runPluginTrigger(PluginTriggerRun& slot, PluginTrigger::When when,
                          std::vector<AlbumArrival> albums);
    // No lyrics in the files -- the lyrics providers enabled, in
    // turn, the first to find them shown. A newer track stops the asking.
    void askLyricsProviders(const QString& entry, const EnginePlayback::State& state,
                            const QString& otherwise);
    void searchLyricsOnGoogle();
    void pasteLyricsToTagger();
    void editLyricsInTagger();
    void openPlayingTrackLyricsInTagger(QString field_name, std::optional<QString> prefill);
    QPointer<QObject> lyrics_provider_run_;
    void playCurrentRow();
    // A tab's track found in the library of the engine the tab plays on.
    [[nodiscard]] bool canLocate(const EngineKey& engine) const;
    void locateInLibrary(const EngineKey& engine, std::string raw_path, bool album);
    void locateCurrentRow(bool album);
    void showMetadataProperties();
    // `work` is the engine that does the file work, or null for
    // this process.
    MetadataPropertiesDialog* openMetadataProperties(std::size_t count,
                                                     MetadataPropertiesSourceReader reader,
                                                     std::shared_ptr<engine::RemoteFileWork> work);
    void showConvertDialog();
    void showConvertForView(QTableView* view);
    void openConvertItems(std::vector<ConvertDialogItem> items);
    void showMetadataForView(QTableView* view);
    // Identify…, over the selected tracks or, none selected, the
    // whole tab: the tag editor on them, Identify open in it.
    void showIdentify();
    void showReplayGainForView(QTableView* view);
    SettingsDialog* showSettingsDialog(SettingsDialog::Page page = SettingsDialog::Page::general);
    void presentInterruptedOperations();
    void removeSelectedRows();
    void transferSelectedRows(QTableView* source, const QString& target_id, bool move);
    [[nodiscard]] static ui::TrackViewLayout defaultTrackViewLayout(
        ui::TrackViewPresentation presentation = ui::TrackViewPresentation::albums_side_artwork);
    void applyTrackViewLayout(ListTab& tab, const ui::TrackViewLayout& layout);
    [[nodiscard]] ui::TrackViewLayout captureTrackViewLayout(const ListTab& tab) const override;
    void applyTrackViewLayout(QTableView* view, ui::TrackViewLayout& state,
                              const ui::TrackViewLayout& layout);
    [[nodiscard]] ui::TrackViewLayout
    captureTrackViewLayout(const QTableView* view, const ui::TrackViewLayout& state) const;
    // The current tab drawn by a list view; every tab of a view
    // drawn again when it changes; a column's header sorting its list.
    void chooseListView(const QString& id);
    void rearrangeListView(ListTab& tab, const ui::TrackViewLayout& captured);
    void redrawListViews();
    void sortListByColumn(QTableView* view, int logical);
    void editListView(bool make_new);
    void setTrackColumnVisible(const QString& column_id, bool visible);
    void resetTrackViewLayout();
    void copyTrackViewLayoutToAllTabs();
    void refreshTrackViewActions();
    void stopBackgroundWork();
    void refreshSelectionStatus() override;
    void refreshSelectionActions();
    [[nodiscard]] QTableView* activeTrackView();
    void showTrackViewHeaderMenu(QTableView* view, const QPoint& position);

    void openFilesDialog();
    void openFolderDialog();

    // Shows or hides this computer's library tab, as Settings says.
    void applyLocalLibraryVisibility();
    // Shows the source the user last chose, or a library by default.
    void selectPreferredSource();
    [[nodiscard]] bool localLibraryShown() const;
    // Quit, as opposed to closing the window: this computer's engine stops
    // too, instead of playing on.
    void quitAndStopEngine();

    void buildLocalPlaybackControls(QMenu* playback_menu);
    void refreshLocalPlaybackControls() override;
    void styleHeader();
    void styleStatusBar();
    void styleSidebars();
    void showReplayGainPreampDialog();
    // The transport view: controls, cursor, output and buffer, all from the
    // engine's state. Resume, listening and gapless are the engine's own.
    void refreshEngineTransport();
    void refreshOutputControls(const EnginePlayback::State& state);
    // The cover of the playing entry's album, from a tab that has it.
    void refreshHeaderCover(const QString& entry);
    void setUpNextCount(int count);
    void refreshTransport() override;
    void buildMprisService();
    void rebuildDeviceMenu();
    // The engines the library can be on, one entry each; and the
    // one chosen, applied as Settings' Save applies it.
    void rebuildLibraryMenu();
    void chooseLibraryEngine(const QString& address);
    void applySavedSettings(const LocalEngineSharing& before);
    // A mode's icon marked as one-shot: on for one track, then off.
    void paintModeIcons();
    [[nodiscard]] QIcon oneShotIcon(const QIcon& plain) const;
    void showCustomPlaybackBufferDialog();
    void refreshPlaybackBufferChecks() override;
    void seekToMs(qint64 position_ms);

    // Folders and Library, plus -- while the tag editor is open -- a
    // temporary page hosting its file list.
    QTabBar* local_source_tabs_{nullptr};
    QTabWidget* tabs_{nullptr};
    QPointer<SearchDialog> search_dialog_;
    QAction* replaygain_action_{nullptr};

    QAction* previous_action_{nullptr};
    QAction* play_pause_action_{nullptr};
    // QAction::setIcon cannot compare icons, so it fires changed on every
    // call — and each ActionChanged makes QToolButton::setDefaultAction add
    // another connection. The 30 Hz transport refresh must therefore only
    // touch the icon when the playing state actually flips.
    std::optional<bool> transport_icon_playing_;
    QAction* stop_action_{nullptr};
    QAction* next_action_{nullptr};
    QAction* duplicate_tab_action_{nullptr};
    QAction* pin_tab_action_{nullptr};
    QAction* save_tab_action_{nullptr};
    QAction* rename_tab_action_{nullptr};
    QAction* close_tab_action_{nullptr};
    QAction* play_selected_action_{nullptr};
    QAction* properties_action_{nullptr};
    QAction* convert_action_{nullptr};
    QAction* identify_action_{nullptr};
    QAction* locate_artist_action_{nullptr};
    QAction* locate_album_action_{nullptr};
    QAction* remove_selected_action_{nullptr};
    QAction* undo_list_action_{nullptr};
    QAction* redo_list_action_{nullptr};
    TrackListFindBar* list_find_bar_{nullptr};
    PlaylistTransferBar* playlist_transfer_bar_{nullptr};
    QAction* export_playlist_action_{nullptr};
    LocalListEditBar* list_edit_bar_{nullptr};
    QMenu* sort_list_menu_{nullptr};
    QAction* reverse_list_action_{nullptr};
    QAction* shuffle_albums_action_{nullptr};
    QAction* deduplicate_list_action_{nullptr};
    QAction* find_list_action_{nullptr};
    QAction* find_next_action_{nullptr};
    QAction* find_previous_action_{nullptr};
    // Workspace › Track list layout lists every list view --
    // shipped and the user's own -- the one shown checked; made again when
    // they change, before `list_views_end_`.
    QMenu* track_layout_menu_{nullptr};
    QAction* list_views_end_{nullptr};
    void rebuildListViewActions();
    QAction* track_layout_reset_action_{nullptr};
    QAction* track_layout_copy_action_{nullptr};
    // Checked when the current list's view is the one new lists start in.
    QAction* track_layout_new_lists_action_{nullptr};
    QSlider* seek_{nullptr};
    QLabel* elapsed_{nullptr};
    QLabel* duration_{nullptr};
    QLabel* now_playing_{nullptr};
    QLabel* now_playing_context_{nullptr};
    QLabel* now_playing_cover_{nullptr};
    // What plays, rated from the header: on the engine of the list it plays
    // from, by its key there.
    ui::RatingStrip* now_playing_rating_{nullptr};
    QString header_rating_hash_;
    EngineKey header_rating_engine_;
    // The playing track a favourite or not -- in the Favorites
    // playlist of the engine playing it -- and, asked, loved on Last.fm.
    QToolButton* favorite_button_{nullptr};
    QAction* favorite_action_{nullptr};
    QString favorite_entry_;
    // The shown track's raw path: the one made a favourite, whatever plays
    // by the time the click arrives.
    std::string favorite_path_;
    void buildFavorite(QWidget* header, QHBoxLayout* layout);
    void refreshFavorite(const EnginePlayback::State& state);
    void showFavorite(bool favorite);
    void toggleFavorite();
    // The group whose cover the header shows, so a tick does not rescale it.
    QString header_cover_key_;
    // The album whose cover the header is waiting for, and the entry playing.
    QString header_cover_wanted_;
    QString header_cover_entry_;
    QLabel* selection_status_{nullptr};
    QSlider* volume_{nullptr};
    QToolButton* device_button_{nullptr};
    QMenu* device_menu_{nullptr};
    QMenu* workspace_menu_{nullptr};
    QMenu* library_menu_{nullptr};
    PluginHost* plugin_host_{nullptr};
    QActionGroup* device_group_{nullptr};
    QMenu* buffer_menu_{nullptr};
    QActionGroup* buffer_group_{nullptr};
    QMenu* tab_context_menu_{nullptr};
    // "Continue with" -- the dynamic playlist rules, filled as the
    // tab menu opens.
    QMenu* continue_menu_{nullptr};
    void fillContinueMenu();
    QMenu* track_context_menu_{nullptr};
    QActionGroup* track_presentation_group_{nullptr};
    QMenu* track_columns_menu_{nullptr};
    QHash<QString, QAction*> track_column_actions_;

    QWidget* sources_panel_{nullptr};
    // Shown in place of a library its engine has not given yet.
    QLabel* library_missing_{nullptr};
    QStackedWidget* source_stack_{nullptr};
    bool applying_track_view_layout_{false};

    QAction* notifications_action_{nullptr};
    [[nodiscard]] EngineLink& localEngine() const;
    // The remote configured in Settings -- by its id once it has said it,
    // "remote" until then. Null when none is configured.
    [[nodiscard]] EngineLink* remoteEngine() const;
    // The engine that does the file work for a view's files, if one does.
    [[nodiscard]] std::shared_ptr<engine::RemoteFileWork> fileWorkOf(QTableView* view) const;
    // That engine, or -- having said in the status bar why `what` cannot be
    // done -- nothing.
    [[nodiscard]] std::shared_ptr<engine::RemoteFileWork> requireFileWork(QTableView* view,
                                                                          const QString& what);
    [[nodiscard]] LocalLibraryPanel* libraryOf(const EngineKey& key) const;
    [[nodiscard]] EnginePlayback* localPlayback() const { return localEngine().playback; }
    [[nodiscard]] EnginePlayback* remotePlayback() const {
        return remoteEngine() != nullptr ? remoteEngine()->playback : nullptr;
    }
    [[nodiscard]] CatalogueSource* localCatalogue() const { return localEngine().catalogue.get(); }
    [[nodiscard]] CatalogueSource* remoteCatalogue() const {
        return remoteEngine() != nullptr ? remoteEngine()->catalogue.get() : nullptr;
    }
    [[nodiscard]] LocalLibraryPanel* localLibrary() const { return localEngine().library; }
    [[nodiscard]] LocalLibraryPanel* remoteLibrary() const {
        return remoteEngine() != nullptr ? remoteEngine()->library : nullptr;
    }
    QTimer* transport_timer_{nullptr};

    QPointer<QDialog> interrupted_operations_dialog_;

    QAction* local_repeat_action_{nullptr};
    QAction* local_random_action_{nullptr};
    QAction* local_album_random_action_{nullptr};
    QAction* local_single_action_{nullptr};
    QAction* local_consume_action_{nullptr};
    std::vector<QToolButton*> local_mode_buttons_;
    QToolButton* local_replaygain_button_{nullptr};
    QActionGroup* local_replaygain_group_{nullptr};
    // Up Next, under the lists.
    QWidget* up_next_section_{nullptr};
    // The side panels, all at once or individually.
    QToolButton* panels_button_{nullptr};
    QMenu* panels_menu_{nullptr};
    QAction* toggle_panels_action_{nullptr};
    void togglePanels();
    void refreshPanelsButton();
    void rebuildPanelsMenu();
    // Each side panel told to keep the Panels button true when it shows or
    // hides.
    void watchSidePanel(QDockWidget* dock);
    QDockWidget* lyrics_dock_{nullptr};
    bool lyrics_shown_{false};
    LyricsPanel* lyrics_panel_{nullptr};
    // The entry whose lyrics the panel shows or awaits -- empty, nothing
    // plays; none, the panel shows nothing current.
    std::optional<QString> lyrics_entry_;
    EnginePlayback::State lyrics_state_;
    std::optional<metadata::Lyrics> current_lyrics_;
    std::optional<QString> current_lyrics_raw_;
    QToolButton* up_next_button_{nullptr};
    QLabel* up_next_icon_{nullptr};
    QLabel* up_next_badge_{nullptr};
    QLabel* device_chevron_{nullptr};
    QString device_icon_name_{QStringLiteral("speaker")};
    ui::QueueTableView* up_next_view_{nullptr};
    QLabel* up_next_status_{nullptr};
    QWidget* buildLastFmSettings(QWidget* parent);
    QWidget* buildListenBrainzSettings(QWidget* parent);
    // ListenBrainz and Last.fm, one page.
    QWidget* buildScrobblingSettings(QWidget* parent);
    void addLastFmActions(QMenu* menu, QTableView* view);
    bool seeking_{false};
    QToolButton* mute_button_{nullptr};
    QHash<QString, int> unmuted_volumes_;
    void refreshMuteButton();
    bool changing_volume_{false};
};

} // namespace trackknife::bench
