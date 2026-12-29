// SPDX-License-Identifier: GPL-3.0-only

// What happens to a library's entries when they are asked for: appended to,
// inserted into or replacing a list, a new list, Up Next -- the same for
// every window. This computer's files are read here (discovery); an engine
// elsewhere's are rows from its index.

#include "workspace/workspace.hpp"

#include "bench/bench_main_window_helpers.hpp"
#include "workspace/file_opening.hpp"
#include "workspace/library_browser.hpp"
#include "workspace/workspace_view.hpp"

#include <QPointer>

#include <algorithm>
#include <ranges>
#include <utility>
#include <vector>

namespace trackknife::bench {

void Workspace::attachLibrary(LibraryBrowser* browser) {
    const QPointer<LibraryBrowser> guard{browser};
    if (auto* engine = link(browser->engine())) {
        engine->browser = browser;
    }
    // The library's folders known: their folders in the outbox, for files
    // on their way there.
    connect(browser, &LibraryBrowser::rootsChanged, this, [this] { makeOutboxFolders(); });
    connect(browser, &LibraryBrowser::actionRequested, this,
            [this, guard](std::vector<persistence::LibraryEntry> entries,
                          const LocalLibraryAction action) {
                if (guard) {
                    libraryAction(*guard, std::move(entries), action);
                }
            });
    connect(browser, &LibraryBrowser::newListRequested, this,
            [this, guard](std::vector<persistence::LibraryEntry> entries, const QString& name) {
                if (guard) {
                    libraryAction(*guard, std::move(entries), LocalLibraryAction::new_list, name);
                }
            });
    connect(browser, &LibraryBrowser::addToListRequested, this,
            [this, guard](std::vector<persistence::LibraryEntry> entries, const QString& id) {
                if (guard) {
                    libraryAddToList(*guard, std::move(entries), id);
                }
            });
    connect(browser, &LibraryBrowser::searchStarted, this, [this, guard](const QString& query) {
        if (guard) {
            librarySearchStarted(*guard, query);
        }
    });
    connect(browser, &LibraryBrowser::searchFailed, this,
            [this, guard](const QString& /*query*/, const QString& why) {
                if (guard) {
                    librarySearchFailed(*guard, why);
                }
            });
    connect(browser, &LibraryBrowser::searchCommitted, this,
            [this, guard](const QString& query, std::vector<LocalTrackRow> rows) {
                if (guard) {
                    librarySearchCommitted(*guard, query, std::move(rows));
                }
            });
    connect(browser, &LibraryBrowser::albumCoverResolved, &covers_, &CoverLoader::supply);
    // Ratings set in a library are stored on its engine, and read from it.
    connect(browser, &LibraryBrowser::ratingsChanged, this, &Workspace::refreshRatings);
}

// Where "Insert next" puts rows: after the playing row in the list playing,
// else after the list's cursor, else at the top.
int Workspace::insertionForNext(const ListTab& target) {
    if (playback_.anchors.document == target.document.id) {
        return playback_.row + 1;
    }
    const auto current = view_->currentRow(target);
    return current >= 0 ? current + 1 : 0;
}

void Workspace::placeFoundRows(const QString& name, std::vector<LocalTrackRow> rows,
                               const LocalLibraryAction action, const EngineKey& engine,
                               const QString& list_view) {
    auto* destination = view_->currentList();
    if (destination == nullptr || EngineKey::of(destination->document) != engine) {
        const auto first = std::ranges::find_if(list_tabs_, [&engine](const auto& tab) {
            return EngineKey::of(tab->document) == engine;
        });
        destination = first != list_tabs_.end() ? first->get()
                      : link(engine) != nullptr ? engineTab(*link(engine))
                                                : nullptr;
    }
    int insertion = -1;
    if (action == LocalLibraryAction::new_list) {
        destination = addScratchList(utf8Bytes(name), engine, true, list_view);
        schedulePersist();
    } else if (destination != nullptr && action == LocalLibraryAction::next) {
        insertion = insertionForNext(*destination);
    }
    if (destination == nullptr) {
        return;
    }
    if (action == LocalLibraryAction::replace) {
        destination->model->replaceRows(std::move(rows), true);
    } else {
        destination->model->appendRows(std::move(rows), insertion);
    }
    markTabDirty(*destination);
    syncArtwork(*destination);
    if (action == LocalLibraryAction::replace && destination->model->rowCount() > 0) {
        playRow(*destination, 0);
    }
}

void Workspace::playFoundRows(std::vector<LocalTrackRow> rows, const EngineKey& engine) {
    if (rows.empty()) {
        return;
    }
    auto* destination = view_->currentList();
    if (destination == nullptr || EngineKey::of(destination->document) != engine) {
        const auto first = std::ranges::find_if(list_tabs_, [&engine](const auto& tab) {
            return EngineKey::of(tab->document) == engine;
        });
        destination = first != list_tabs_.end() ? first->get()
                      : link(engine) != nullptr ? engineTab(*link(engine))
                                                : nullptr;
    }
    if (destination == nullptr) {
        return;
    }
    const int first_row = destination->model->rowCount();
    destination->model->appendRows(std::move(rows), -1);
    markTabDirty(*destination);
    syncArtwork(*destination);
    schedulePersist();
    view_->showList(*destination);
    if (first_row < destination->model->rowCount()) {
        playRow(*destination, first_row);
    }
}

void Workspace::addDroppedPaths(const QString& id, const EngineKey& files_engine,
                                std::vector<std::string> paths, const int row) {
    auto* destination = tabForDocument(id);
    if (destination == nullptr) {
        return;
    }
    const auto into = EngineKey::of(destination->document);
    // From another engine's library: as this list's engine sees those files,
    // where it can.
    // This computer's -- from a file manager, say: found here, folders and
    // CUE sheets opened, then each as the list's engine reaches it
    // (FileOpening::finish).
    if (files_engine.isLocal()) {
        opening_->open(std::move(paths), id, row);
        return;
    }
    // Another engine's files are not this list's engine's to play.
    if (files_engine != into) {
        leftOutOfAnotherEngine(paths.size(), files_engine, into);
        return;
    }
    if (paths.empty()) {
        return;
    }
    // A remote's paths are its machine's; looking for them here,
    // as discovery does, would find nothing without a mount.
    insertRemotePaths(*destination, std::move(paths), row);
}

void Workspace::enqueueLibraryRequests(LibraryBrowser& browser,
                                       std::vector<persistence::LibraryEntry> entries,
                                       int position) {
    browser.resolveEntryRows(std::move(entries),
                             [self = QPointer{this}, position,
                              engine = browser.engine()](std::vector<LocalTrackRow> rows) {
                                 if (self) {
                                     self->enqueueLocalRequests(std::move(rows), position, engine);
                                 }
                             });
}

void Workspace::libraryAction(LibraryBrowser& browser,
                              std::vector<persistence::LibraryEntry> entries,
                              const LocalLibraryAction action, const QString& name) {
    if (entries.empty()) {
        return;
    }
    // A new list is called what it was named, else after what went into it.
    const auto list_name = !name.trimmed().isEmpty() ? utf8Bytes(name.trimmed())
                           : entries.size() == 1U    ? entries.front().label
                                                     : std::string{"Library selection"};
    const auto engine = browser.engine();
    auto* link = this->link(engine);
    if (link == nullptr) {
        return;
    }
    // Every library alike, this computer's too: its engine gives the rows of
    // what was chosen, as the library knows them.
    if (action == LocalLibraryAction::request_next || action == LocalLibraryAction::request_end) {
        const auto position = action == LocalLibraryAction::request_next ? 0 : -1;
        enqueueLibraryRequests(browser, std::move(entries), position);
        return;
    }
    ListTab* target = nullptr;
    if (action == LocalLibraryAction::new_list) {
        target = addScratchList(list_name, engine, true);
        schedulePersist();
    } else {
        // Into the list on screen when it is of the library's engine, else
        // that engine's own: a file never lands in a list of an engine that
        // does not hold it.
        target = view_->currentList();
        if (target == nullptr || EngineKey::of(target->document) != engine) {
            target = engineTab(*link);
        }
    }
    if (target == nullptr) {
        return;
    }
    const auto insertion = action == LocalLibraryAction::next ? insertionForNext(*target) : -1;
    const auto id = document_text(target->document.id);
    browser.resolveEntryRows(
        std::move(entries), [this, id, action, insertion](std::vector<LocalTrackRow> rows) {
            auto* destination = tabForDocument(id);
            if (destination == nullptr || rows.empty()) {
                return;
            }
            if (action == LocalLibraryAction::replace) {
                destination->model->replaceRows(std::move(rows), true);
            } else {
                destination->model->appendRows(std::move(rows), insertion);
            }
            markTabDirty(*destination);
            syncArtwork(*destination);
            schedulePersist();
            view_->showList(*destination);
            if (action == LocalLibraryAction::replace && destination->model->rowCount() > 0) {
                playRow(*destination, 0);
            }
        });
}

void Workspace::libraryAddToList(LibraryBrowser& browser,
                                 std::vector<persistence::LibraryEntry> entries,
                                 const QString& id) {
    if (tabForDocument(id) == nullptr || entries.empty()) {
        return;
    }
    browser.resolveEntryRows(std::move(entries), [this, id](std::vector<LocalTrackRow> rows) {
        auto* destination = tabForDocument(id);
        if (destination == nullptr || rows.empty()) {
            return;
        }
        const auto count = rows.size();
        destination->model->appendRows(std::move(rows));
        markTabDirty(*destination);
        syncArtwork(*destination);
        schedulePersist();
        view_->showMessage(QStringLiteral("Added %1 to “%2”")
                               .arg(count == 1U ? QStringLiteral("1 track")
                                                : QStringLiteral("%1 tracks").arg(count),
                                    displayText(destination->document.name)),
                           4'000);
    });
}

// A search kept as an ordinary working list of its engine --
// opened as Enter is pressed, saying it is being collected, and filled when
// the results come.
void Workspace::librarySearchStarted(LibraryBrowser& browser, const QString& query) {
    persistence::ListDocument document{
        .id = core::StableId::random(),
        .kind = persistence::ListKind::scratch,
        .name = utf8Bytes(QStringLiteral("Search: %1").arg(query)),
        .pinned = false,
        .dirty = false,
        .items = {},
    };
    if (!browser.engine().isLocal()) {
        document.engine = browser.engine().stored();
    }
    auto* opened = addList(std::move(document), true);
    opened->notice = tr("Collecting the tracks for “%1”…").arg(query);
    view_->refreshEmptyMessage(*opened);
    pending_searches_[&browser].push_back(opened->document.id);
}

void Workspace::librarySearchFailed(LibraryBrowser& browser, const QString& why) {
    auto& pending = pending_searches_[&browser];
    if (pending.empty()) {
        return;
    }
    const auto id = pending.front();
    pending.pop_front();
    // Left open, saying why: closed by itself, it would be gone before it
    // was read.
    if (auto* tab = tabForDocument(id); tab != nullptr) {
        tab->notice = why;
        view_->refreshEmptyMessage(*tab);
    }
}

void Workspace::librarySearchCommitted(LibraryBrowser& browser, const QString& query,
                                       std::vector<LocalTrackRow> rows) {
    auto& pending = pending_searches_[&browser];
    ListTab* destination = nullptr;
    if (!pending.empty()) {
        const auto id = pending.front();
        pending.pop_front();
        destination = tabForDocument(id);
        // Closed while it was being collected: not wanted any more.
        if (destination == nullptr) {
            return;
        }
        destination->notice.clear();
        view_->refreshEmptyMessage(*destination);
    } else {
        persistence::ListDocument document{
            .id = core::StableId::random(),
            .kind = persistence::ListKind::scratch,
            .name = utf8Bytes(QStringLiteral("Search: %1").arg(query)),
            .pinned = false,
            .dirty = false,
            .items = {},
        };
        if (!browser.engine().isLocal()) {
            document.engine = browser.engine().stored();
        }
        destination = addList(std::move(document), true);
    }
    destination->model->appendRows(std::move(rows));
    markTabDirty(*destination);
    syncArtwork(*destination);
}

} // namespace trackknife::bench
