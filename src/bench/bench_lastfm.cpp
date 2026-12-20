// SPDX-License-Identifier: GPL-3.0-only

#include "bench/bench_main_window.hpp"
#include "bench/lastfm_service.hpp"
#include "workspace/desktop_presence.hpp"
#include "workspace/workspace.hpp"

#include <QMenu>
#include <QTableView>

namespace trackknife::bench {

void BenchMainWindow::addLastFmActions(QMenu* menu, QTableView* view) {
    if (!workspace_->desktop_->lastfm_ || !view->selectionModel())
        return;
    QString artist, title;
    const auto rows = view->selectionModel()->selectedRows();
    if (rows.size() == 1) {
        if (auto* model = qobject_cast<LocalListModel*>(view->model())) {
            const auto& track = model->rows()[static_cast<std::size_t>(rows.first().row())];
            artist = QString::fromStdString(track.artist);
            title = QString::fromStdString(track.title);
        }
    }
    auto* submenu = menu->addMenu(QStringLiteral("Last.fm"));
    const bool available = !artist.isEmpty() && !title.isEmpty();
    submenu->setEnabled(available);
    auto* info = submenu->addAction(QStringLiteral("Checking loved state…"));
    info->setEnabled(false);
    for (const auto& op : {QStringLiteral("love"), QStringLiteral("unlove")}) {
        auto* action =
            submenu->addAction(op == QStringLiteral("love") ? QStringLiteral("Love track")
                                                            : QStringLiteral("Unlove track"));
        connect(action, &QAction::triggered, this, [this, op, artist, title] {
            workspace_->desktop_->lastfm_->execute(op, {artist, title});
        });
    }
    auto receive = [info, artist, title](const QString& op, const QJsonObject& state,
                                         const QString& error) {
        if (op != QStringLiteral("info"))
            return;
        if (!error.isEmpty()) {
            info->setText(error);
            return;
        }
        if (state.value("artist").toString() == artist && state.value("title").toString() == title)
            info->setText(state.value("loved").toBool() ? QStringLiteral("♥ Loved on Last.fm")
                                                        : QStringLiteral("Not loved on Last.fm"));
    };
    connect(workspace_->desktop_->lastfm_, &LastFmService::completed, submenu, receive);
    connect(submenu, &QMenu::aboutToShow, submenu, [this, artist, title] {
        workspace_->desktop_->lastfm_->execute(QStringLiteral("info"), {artist, title});
    });
}
} // namespace trackknife::bench
