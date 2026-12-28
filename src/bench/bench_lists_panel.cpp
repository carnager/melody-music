// SPDX-License-Identifier: GPL-3.0-only

// The lists as a pane beside the tracks -- every engine's, open
// here or not -- instead of as a tab bar.

#include "bench/bench_main_window.hpp"
#include "bench/bench_main_window_helpers.hpp"
#include "bench/dialog_helpers.hpp"
#include "bench/lists_panel.hpp"
#include "bench/playback_tab_widget.hpp"
#include "workspace/lists_catalog.hpp"
#include "workspace/workspace.hpp"

#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTableView>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <unordered_map>

namespace trackknife::bench {

void BenchMainWindow::buildListsPanel() {
    // Every engine's lists, open here or not -- what the library's
    // Playlists show, and what saves and closes them.
    lists_catalog_ = new ListsCatalog(*workspace_, this);
    connect(lists_catalog_, &ListsCatalog::changed, this, &BenchMainWindow::refreshListsPanel);
    connect(lists_catalog_, &ListsCatalog::closeWanted, this, [this](const QString& id) {
        if (auto* open = workspace_->tabForDocument(id); open != nullptr) {
            closeTabAt(tabs_->indexOf(open->view));
        }
    });
    connect(lists_catalog_, &ListsCatalog::saveWanted, this, [this] { saveCurrentList(); });
    lists_present_timer_ = new QTimer(this);
    lists_present_timer_->setSingleShot(true);
    lists_present_timer_->setInterval(0);
    connect(lists_present_timer_, &QTimer::timeout, this, &BenchMainWindow::presentListsPanel);
}

bool BenchMainWindow::playlistsShown() const {
    return playlists_panel_ != nullptr && source_stack_ != nullptr &&
           source_stack_->currentWidget() == playlists_panel_;
}

void BenchMainWindow::followLibraryPlaylists() {
    if (playlistsShown() && !(playlists_engine_ == workspace_->libraryKey())) {
        playlists_engine_ = workspace_->libraryKey();
        fetchEngineLists();
        refreshListsPanel();
    }
}

void BenchMainWindow::fetchEngineLists() {
    if (lists_catalog_ != nullptr && playlistsShown()) {
        lists_catalog_->fetch();
    }
}

void BenchMainWindow::refreshListsPanel() {
    if (lists_present_timer_ != nullptr && playlistsShown()) {
        lists_present_timer_->start();
    }
}

void BenchMainWindow::presentListsPanel() {
    if (playlists_view_ == nullptr) {
        return;
    }
    // What is open here as this window has it, gathered again.
    {
        const QSignalBlocker blocker{lists_catalog_};
        lists_catalog_->present();
    }
    // The library's playlists, then the others' under their engine's name:
    // a list closed on this computer is found here too.
    std::vector<ListsPanel::Group> shown;
    QStringList counts;
    for (const auto& group : lists_catalog_->groups()) {
        const bool library = group.engine == playlists_engine_;
        if (!library && group.lists.empty()) {
            continue;
        }
        ListsPanel::Group playlists{.name =
                                        library ? QString{} : workspace_->tabGroup(group.engine),
                                    .engine = group.engine,
                                    .lists = {},
                                    .note = group.note};
        for (const auto& list : group.lists) {
            playlists.lists.push_back({.id = list.id,
                                       .name = list.name,
                                       .saved = list.saved,
                                       .open = list.open,
                                       .dirty = list.dirty,
                                       .playing = list.playing,
                                       .tracks = list.tracks});
        }
        if (playlists.lists.empty() && playlists.note.isEmpty()) {
            playlists.note =
                QStringLiteral("Create a playlist or open music in a tab to get started.");
        }
        // How many, and on which engine: "2 playlists on gemenon, 3 on this
        // computer".
        const auto count = playlists.lists.size();
        const auto where = workspace_->engineName(group.engine);
        if (library) {
            counts.prepend((count == 0U ? QStringLiteral("No playlists on %1")
                            : count == 1U
                                ? QStringLiteral("1 playlist on %1")
                                : QString::number(count) + QStringLiteral(" playlists on %1"))
                               .arg(where));
            shown.insert(shown.begin(), std::move(playlists));
        } else {
            counts.push_back(QStringLiteral("%1 on %2").arg(count).arg(where));
            shown.push_back(std::move(playlists));
        }
    }
    const auto* current = currentListTab();
    playlists_view_->present(shown, current != nullptr
                                        ? QString::fromStdString(current->document.id.to_string())
                                        : QString{});
    playlists_status_->setText(counts.join(QStringLiteral(", ")));
}

void BenchMainWindow::showListsMenu(ListsPanel* panel, const QPoint& position) {
    auto* item = panel->itemAt(position);
    const auto id = ListsPanel::idOf(item);
    const auto engine = item != nullptr ? ListsPanel::engineOf(item) : playlists_engine_;
    QMenu menu(panel);
    if (item != nullptr && !id.isEmpty()) {
        auto* tab = workspace_->tabForDocument(id);
        const auto name = item->text(0).remove(QRegularExpression(QStringLiteral(" \\*$")));
        if (tab == nullptr) {
            menu.addAction(QStringLiteral("Open"), this,
                           [this, engine, id] { lists_catalog_->open(engine, id); });
        } else {
            auto* close = menu.addAction(QStringLiteral("Close"), this, [this, id] {
                if (auto* open = workspace_->tabForDocument(id)) {
                    closeTabAsked(tabs_->indexOf(open->view));
                }
            });
            close->setEnabled(!tab->document.pinned);
            if (tab->document.kind != persistence::ListKind::saved || tab->document.dirty) {
                menu.addAction(QStringLiteral("Save"), this,
                               [this, engine, id] { lists_catalog_->save(engine, id); });
            }
        }
        menu.addAction(QStringLiteral("Rename…"), this, [this, engine, id, name] {
            promptTextDialog(this, QStringLiteral("Rename list"), QStringLiteral("Name:"), name,
                             [this, engine, id, name](const QString& value) {
                                 const auto chosen = value.trimmed();
                                 if (!chosen.isEmpty() && chosen != name) {
                                     lists_catalog_->rename(engine, id, chosen);
                                 }
                             });
        });
        menu.addAction(QStringLiteral("Delete…"), this, [this, engine, id, name] {
            auto* question = new QMessageBox(
                QMessageBox::Question, QStringLiteral("Delete list"),
                QStringLiteral(
                    "Delete “%1” for everyone on this engine? The music files stay in place.")
                    .arg(name),
                QMessageBox::Cancel, this);
            question->setObjectName(QStringLiteral("bench-lists-delete"));
            question->setAttribute(Qt::WA_DeleteOnClose);
            question->setOption(QMessageBox::Option::DontUseNativeDialog);
            auto* remove =
                question->addButton(QStringLiteral("Delete"), QMessageBox::DestructiveRole);
            remove->setObjectName(QStringLiteral("bench-lists-delete-confirm"));
            connect(question, &QMessageBox::buttonClicked, this,
                    [this, engine, id, remove](QAbstractButton* clicked) {
                        if (clicked == remove) {
                            lists_catalog_->remove(engine, id);
                        }
                    });
            question->open();
        });
        menu.addSeparator();
    }
    menu.addAction(QIcon::fromTheme(QStringLiteral("list-add")), QStringLiteral("New list"), this,
                   [this, engine] { createListOn(engine); });
    menu.exec(panel->viewport()->mapToGlobal(position));
}

} // namespace trackknife::bench
