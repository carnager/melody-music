// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "bench/local_list_model.hpp"
#include "trackknife/lists/list_view.hpp"

#include <QDialog>
#include <QHash>
#include <QImage>
#include <QStringList>

#include <string>
#include <vector>

class QLabel;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace trackknife::bench {

class ListViewEditor;

// Every list layout: the shipped ones, which can only be copied, and the
// user's own, with what uses each, beside an editor of the one chosen. A
// layout is only ever made here by New or Copy. Nothing changes until Save.
class ListLayoutsDialog final : public QDialog {
    Q_OBJECT

  public:
    // `current`: the layout shown first. `tabs`: how many tabs each is used
    // by. `rows`, `covers`: a few of the list's own, to preview.
    ListLayoutsDialog(std::vector<lists::ListView> views, const QString& current,
                      QHash<QString, int> tabs, std::vector<LocalTrackRow> rows,
                      const QHash<QString, QImage>& covers, QWidget* parent);

    // The saved searches opening in each layout, once they are read.
    void setSearches(QHash<QString, QStringList> searches) { searches_ = std::move(searches); }
    // Whether there is a tab for Use in this tab.
    void setTabOpen(bool open);
    // The preview's rows: their listening history, where a layout reads it, is
    // asked of the list's engine by whoever opened the window.
    [[nodiscard]] LocalListModel* previewModel() const noexcept;

  signals:
    // The user's own layouts, as they are to be from now on.
    void saved(const std::vector<lists::ListView>& own);
    // The layout for the tab the window was opened from; after `saved`.
    void chosen(const QString& id);

  private:
    void fillList();
    void select(const std::string& id);
    void showCurrent();
    void takeEdit();
    void add(lists::ListView view, const QString& name);
    void removeCurrent();
    void check();
    bool save();
    [[nodiscard]] QString usedBy(const lists::ListView& view) const;
    [[nodiscard]] QStringList problems(const lists::ListView& view) const;
    [[nodiscard]] lists::ListView* current();

    std::vector<lists::ListView> views_;
    // The names they were saved with: two that already share one may keep it.
    QHash<QString, QString> saved_names_;
    QHash<QString, int> tabs_;
    QHash<QString, QStringList> searches_;
    std::string shown_;
    bool dirty_{false};
    bool tab_open_{true};

    QTreeWidget* list_{nullptr};
    QPushButton* remove_{nullptr};
    ListViewEditor* editor_{nullptr};
    QLabel* problems_{nullptr};
    QPushButton* use_{nullptr};
    QPushButton* save_{nullptr};
};

} // namespace trackknife::bench
