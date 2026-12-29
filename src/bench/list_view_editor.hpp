// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "bench/local_list_model.hpp"
#include "trackknife/lists/list_view.hpp"

#include <QHash>
#include <QImage>
#include <QTimer>
#include <QWidget>

#include <optional>
#include <string>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QTabWidget;

namespace trackknife::ui {
class QueueTableView;
}

namespace trackknife::bench {

// What is wrong with a list view, each said where it is; none, and it can be
// saved.
[[nodiscard]] QStringList listViewProblems(const lists::ListView& view);

// Edits one list view, or shows a shipped one, which cannot be changed. Its
// columns are a list, each chosen to edit what it shows and what beneath; its
// rows and its grouping are pages of their own. Beneath every expression, what
// it gives for the list's first track or what is wrong with it; below it all,
// the list's first rows drawn by the view as edited.
class ListViewEditor final : public QWidget {
    Q_OBJECT

  public:
    // `rows`, `covers`: a few of the list's own rows and their albums'
    // covers, to preview.
    ListViewEditor(std::vector<LocalTrackRow> rows, const QHash<QString, QImage>& covers,
                   QWidget* parent);

    void setView(const lists::ListView& view);
    // As edited so far.
    [[nodiscard]] const lists::ListView& view() const noexcept { return view_; }
    // To name one just made.
    void chooseName();
    // The preview's rows: their listening history, where the view reads it,
    // is asked of the list's engine by whoever opened the editor.
    [[nodiscard]] LocalListModel* previewModel() const noexcept { return preview_model_; }

  signals:
    void changed();

  private:
    // An expression's field and the line beneath it saying what it gives.
    struct Field {
        QLineEdit* edit{nullptr};
        QLabel* note{nullptr};
        titleformat::FormatContextKind context{titleformat::FormatContextKind::list_item};
        // A group header's, read with group_tracks and group_length.
        bool header{false};
        // Where a problem with it is, as validate_list_view says.
        std::string where;
    };
    [[nodiscard]] QWidget* expressionField(Field& field, const char* name,
                                           const QString& placeholder,
                                           titleformat::FormatContextKind context);
    [[nodiscard]] QWidget* columnsPage();
    [[nodiscard]] QWidget* rowsPage();
    [[nodiscard]] QWidget* groupingPage();
    void fill();
    void fillColumnList();
    void showColumn(int row);
    void readColumn();
    void readEdits();
    void edited();
    void check();
    // Says beneath the field what it gives, or its problem.
    void note(Field& field, const std::vector<lists::ViewProblem>& problems) const;
    void preview();
    // The first track again, once more is known of it (its history).
    void refreshExample();
    void addColumn();
    void removeColumn();
    void moveColumn(int by);
    [[nodiscard]] lists::ViewColumn* currentColumn();

    lists::ListView view_;
    bool filling_{false};
    int shown_column_{-1};
    QTimer preview_timer_;
    // The list's first track, which the notes are about.
    std::optional<lists::OwnedViewRow> example_;
    std::size_t example_tracks_{0U};

    QLineEdit* name_{nullptr};
    QLabel* shipped_note_{nullptr};
    QTabWidget* pages_{nullptr};
    // Columns.
    QListWidget* columns_{nullptr};
    QPushButton* remove_column_{nullptr};
    QLabel* column_note_{nullptr};
    QPushButton* reset_column_{nullptr};
    QLineEdit* column_title_{nullptr};
    Field column_display_;
    Field column_second_;
    Field column_sort_;
    Field column_style_;
    QComboBox* column_align_{nullptr};
    QCheckBox* column_expands_{nullptr};
    // Rows.
    QComboBox* row_lines_{nullptr};
    QComboBox* artwork_{nullptr};
    Field row_style_;
    // Grouping.
    QComboBox* grouping_{nullptr};
    QWidget* expression_grouping_{nullptr};
    Field group_key_;
    Field group_title_;
    Field group_details_;
    QCheckBox* subgroup_{nullptr};
    Field subgroup_key_;
    Field subgroup_label_;
    // The rest.
    LocalListModel* preview_model_{nullptr};
    ui::QueueTableView* preview_{nullptr};
};

} // namespace trackknife::bench
