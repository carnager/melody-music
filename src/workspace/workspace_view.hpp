// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "workspace/workspace_types.hpp"

#include "uicommon/track_view_layout.hpp"

#include <QObject>
#include <QString>

#include <cstdint>
#include <functional>
#include <vector>

namespace trackknife::bench {

// What the workspace asks of the window drawing it: to say
// something, and -- while the window's logic moves into the workspace --
// the parts of it that have not moved yet. The window implements it.

class WorkspaceView {
  public:
    WorkspaceView() = default;
    WorkspaceView(const WorkspaceView&) = delete;
    WorkspaceView& operator=(const WorkspaceView&) = delete;
    virtual ~WorkspaceView() = default;

    // The saved workspace is restored -- `restored`, or it could not be read.
    virtual void workspaceRestored(bool restored) = 0;
    // A passing message, gone after `timeout_ms`.
    virtual void showMessage(const QString& text, int timeout_ms) = 0;
    // The library -- on whichever engine holds it -- changed, or
    // albums came into it, each once whole. For what runs on them.
    virtual void libraryChanged() {}
    virtual void albumsAdded(const std::vector<AlbumArrival>& /*albums*/) {}
    // The listening room an engine is in changed -- who listens,
    // what is suggested, a vote. For the panels that show it.
    virtual void listeningRoomChanged() {}

    // The lists as the window shows them. A list added is drawn, and shown
    // at once when `select`; the list on show is the current one.
    virtual void listAdded(ListTab& tab, bool select) = 0;
    virtual void showList(ListTab& tab) = 0;
    [[nodiscard]] virtual ListTab* currentList() = 0;
    [[nodiscard]] virtual std::vector<ListTab*> listsInOrder() = 0;
    // The row a list's cursor is on, or -1.
    [[nodiscard]] virtual int currentRow(const ListTab& tab) = 0;
    // How a list's columns are arranged now, to be saved with it.
    [[nodiscard]] virtual ui::TrackViewLayout captureTrackViewLayout(const ListTab& tab) const = 0;
    // Who owns a list's model: it has to outlive what shows it.
    [[nodiscard]] virtual QObject* modelParent() = 0;
    // A list's name, kind or state changed.
    virtual void refreshTabChrome(ListTab& tab) = 0;
    // What an empty list says changed (ListTab::notice).
    virtual void refreshEmptyMessage(ListTab& tab) = 0;
    // The list edits that can be undone or redone changed.
    virtual void refreshListHistoryActions() = 0;
    // What is selected changed, or what it is.
    virtual void refreshSelectionStatus() = 0;
    // What plays, or how, changed: the transport, the cursor on the playing
    // row (brought into view when `jump`), and the mode controls.
    virtual void refreshTransport() = 0;
    virtual void refreshPlaybackCursor(bool jump) = 0;
    virtual void refreshLocalPlaybackControls() = 0;
    // The playback buffer profile chosen changed.
    virtual void refreshPlaybackBufferChecks() = 0;
    // Up Next changed.
    virtual void refreshUpNext() = 0;
    // The engines. One connected is shown -- its library among the sources
    // -- and one attached, now answering, is named as it says; one about to
    // be let go of is no longer shown, and when it is gone what was chosen
    // among them is chosen again. Settings' engines were connected again.
    virtual void engineConnected(EngineLink& engine) = 0;
    virtual void engineAttached(EngineLink& engine) = 0;
    // It took the id it gave in place of `from`, and its lists
    // with it when `lists_follow`.
    virtual void engineRekeyed(EngineLink& engine, const EngineKey& from, bool lists_follow) = 0;
    virtual void engineRemoving(EngineLink& engine) = 0;
    virtual void engineRemoved() = 0;
    virtual void enginesSynced() = 0;
    // An engine's lists changed, or who has which.
    virtual void engineListsChanged() = 0;
    // One engine's stored ratings changed.
    virtual void engineRatingsChanged(const EngineKey& engine,
                                      const QHash<QString, unsigned>& ratings) = 0;
    // File work the engines could not settle; `reported_now` when some is new.
    virtual void engineInterruptionsChanged(bool reported_now) = 0;
    // An album's cover arrived: whatever shows it outside the lists -- the
    // player's header -- may now.
    virtual void artworkLoaded(const QString& key) = 0;
    // Tags were written to a file: panels showing that file's metadata
    // (such as Lyrics) can reload from the engine.
    virtual void metadataCommitted(const std::string& /*raw_path*/) {}
};

} // namespace trackknife::bench
