// SPDX-License-Identifier: GPL-3.0-only

// The playlists as a pane beside the tracks: every engine's.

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
    lists_catalog_ = new ListsCatalog(*workspace_, this);
    connect(lists_catalog_, &ListsCatalog::changed, this, &BenchMainWindow::refreshListsPanel);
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
    {
        const QSignalBlocker blocker{lists_catalog_};
        lists_catalog_->present();
    }
    // The library's playlists, then the others' under their engine's name.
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
                                       .open = list.open,
                                       .playing = list.playing,
                                       .tracks = list.tracks});
        }
        if (playlists.lists.empty() && playlists.note.isEmpty()) {
            playlists.note = QStringLiteral("Save a tab with Ctrl+S to keep it as a playlist.");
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
    playlists_view_->present(shown, current != nullptr && !current->document.playlist.is_nil()
                                        ? document_text(current->document.playlist)
                                        : QString{});
    playlists_status_->setText(counts.join(QStringLiteral(", ")));
}

void BenchMainWindow::showListsMenu(ListsPanel* panel, const QPoint& position) {
    auto* item = panel->itemAt(position);
    const auto id = ListsPanel::idOf(item);
    const auto engine = item != nullptr ? ListsPanel::engineOf(item) : playlists_engine_;
    QMenu menu(panel);
    if (item != nullptr && !id.isEmpty()) {
        const auto name = item->text(0);
        menu.addAction(QStringLiteral("Open"), this,
                       [this, engine, id] { lists_catalog_->open(engine, id); });
        menu.addAction(QStringLiteral("Rename…"), this, [this, engine, id, name] {
            promptTextDialog(this, QStringLiteral("Rename playlist"), QStringLiteral("Name:"), name,
                             [this, engine, id, name](const QString& value) {
                                 const auto chosen = value.trimmed();
                                 if (!chosen.isEmpty() && chosen != name) {
                                     lists_catalog_->rename(engine, id, chosen);
                                 }
                             });
        });
        menu.addAction(QStringLiteral("Delete…"), this, [this, engine, id, name] {
            auto* question = new QMessageBox(
                QMessageBox::Question, QStringLiteral("Delete playlist"),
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
    menu.addAction(QIcon::fromTheme(QStringLiteral("list-add")), QStringLiteral("New playlist…"),
                   this, [this, engine] {
                       promptTextDialog(this, QStringLiteral("New playlist"),
                                        QStringLiteral("Name:"), QString{},
                                        [this, engine](const QString& name) {
                                            lists_catalog_->create(engine, name);
                                        });
                   });
    menu.exec(panel->viewport()->mapToGlobal(position));
}

} // namespace trackknife::bench
