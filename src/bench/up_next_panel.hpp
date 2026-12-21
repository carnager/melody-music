// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <QWidget>

#include <cstdint>
#include <vector>

class QLabel;
class QToolBar;
class QToolButton;

namespace trackknife::ui {
class QueueTableView;
}

namespace trackknife::audio {
enum class RequestEdit;
}

namespace trackknife::bench {

class LocalListModel;
class Workspace;

class UpNextPanel final : public QWidget {
  public:
    UpNextPanel(Workspace& workspace, QAction* toggle, QWidget* parent);

    [[nodiscard]] ui::QueueTableView* view() const { return view_; }
    void refresh();
    void editSelection(audio::RequestEdit action, int destination = -1);

  private:
    void refreshSelection();
    void replaceRows();

    Workspace& workspace_;
    LocalListModel* model_;
    ui::QueueTableView* view_;
    QLabel* status_;
    QToolBar* toolbar_;
    QToolButton* resume_;
    QAction* remove_;
    QAction* move_up_;
    QAction* move_down_;
    QAction* clear_;
    QAction* undo_;

    // An occurrence can be selected independently of another copy of the same track.
    std::vector<std::uint64_t> ids_;
    std::uint64_t revision_{0};
};

} // namespace trackknife::bench
