// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// Files and folders opened into a list -- dropped, opened from the command
// line, added from a folder: walked by this computer's engine (CUE sheets
// expanded) and put into the list where asked, one opening at a time and
// not before that engine is reached. Part of a Workspace.

#include "workspace/workspace_types.hpp"

#include <QFutureWatcher>
#include <QObject>
#include <QPersistentModelIndex>
#include <QString>

#include <deque>
#include <string>
#include <vector>

namespace trackknife::bench {

class Workspace;

// Run on a worker. Folder traversal and CUE expansion belong to the engine.
[[nodiscard]] DiscoveryOutcome discoverFiles(const std::shared_ptr<engine::RemoteFileWork>& work,
                                             const std::vector<std::string>& paths);

// The folder all of `rows` are in, by name: what a list made for them is
// called. Empty where they share none.
[[nodiscard]] QString folderNameOf(const std::vector<LocalTrackRow>& rows);

class FileOpening final : public QObject {
    Q_OBJECT

  public:
    explicit FileOpening(Workspace& workspace);

    // `raw_paths` into the list `target_document_id`, at `insertion_row`
    // (-1: the end) -- or, `replace_and_play`, in place of its rows, the
    // first then played.
    void open(std::vector<std::string> raw_paths, QString target_document_id, int insertion_row,
              bool replace_and_play = false);
    // The next of what was asked, once this computer's engine is reached.
    void openNext();
    [[nodiscard]] bool running() const { return running_; }
    // Waits for an opening under way, at close.
    void finishNow();

  private:
    void finish();

    Workspace& workspace_;
    QFutureWatcher<DiscoveryOutcome> watcher_;
    QString target_document_;
    int insertion_row_{-1};
    QPersistentModelIndex insertion_anchor_;
    bool anchored_{false};
    bool replace_and_play_{false};
    bool running_{false};
    std::deque<PendingDiscovery> pending_;
};

} // namespace trackknife::bench
