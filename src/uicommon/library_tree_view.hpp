// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include <QIcon>
#include <QPersistentModelIndex>
#include <QStyledItemDelegate>
#include <QTreeView>

#include <functional>
#include <vector>

namespace trackknife::ui {

// The library tree: artists, albums and tracks, with buttons on the row under
// the mouse. What a row looks like is the model's business, supplied through
// the delegate's presentation.
class LibraryTreeView final : public QTreeView {
  public:
    explicit LibraryTreeView(QWidget* parent = nullptr);

    // A button, and what the callback is told when it is pressed.
    struct Action {
        int id{0};
        QIcon icon;
        QString label;
    };
    void setActions(std::vector<Action> actions, int icon_extent);
    [[nodiscard]] const std::vector<Action>& actions() const noexcept { return actions_; }
    void setActionCallback(std::function<void(const QModelIndex&, int)> callback);
    void setActionsAvailable(std::function<bool(const QModelIndex&)> available);
    [[nodiscard]] bool actionsAvailable(const QModelIndex& index) const;

    [[nodiscard]] QModelIndex hoverIndex() const;
    // By place among actions(); -1 over none.
    [[nodiscard]] int hoverAction() const noexcept;
    void completePendingExpansions();
    void cancelPendingExpansions();

    [[nodiscard]] QRect actionRect(const QRect& row_rect, int action) const;

  protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void leaveEvent(QEvent* event) override;
    bool viewportEvent(QEvent* event) override;
    void startDrag(Qt::DropActions supported_actions) override;

  private:
    void toggleBranch(const QModelIndex& index);
    [[nodiscard]] int actionAt(const QModelIndex& index, const QPoint& position) const;

    QPersistentModelIndex hover_index_;
    QPersistentModelIndex pressed_index_;
    QPoint pressed_position_;
    std::vector<QPersistentModelIndex> pending_expansions_;
    int hover_action_{-1};
    int pressed_action_{-1};
    bool pressed_expanded_{false};
    bool drag_started_{false};
    std::function<void(const QModelIndex&, int)> action_callback_;
    std::function<bool(const QModelIndex&)> actions_available_;
    std::vector<Action> actions_;
    int action_icon_extent_{12};
};

class LibraryTreeDelegate final : public QStyledItemDelegate {
  public:
    // The row subtitle role a model provides.
    static constexpr int secondaryTextRole = Qt::UserRole + 6;

    struct Presentation {
        bool track{false};
        bool album{false};
        bool root{false};
        // An artist: one line, circular photo or initials avatar, and `count`.
        bool artist{false};
        // A custom view's group (genre, year, folder): rounded initials tile.
        bool group{false};
        QString secondary;
        // Shown quietly at the row's end, such as an artist's album count.
        QString count;
        // Painted as stars over the album cover when non-zero.
        unsigned album_rating{0U};
    };
    LibraryTreeDelegate(LibraryTreeView* view,
                        std::function<Presentation(const QModelIndex&)> presentation);

    [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option,
                                 const QModelIndex& index) const override;
    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override;
    [[nodiscard]] bool shouldShowRowTooltip(const QModelIndex& index, const QRect& row_rect,
                                            const QFont& font) const;
    // An artist's initials on a tile coloured by the name, as the track
    // lists draw an album without a cover -- else on a quiet grey one.
    void setColouredInitials(bool coloured) noexcept { coloured_initials_ = coloured; }
    [[nodiscard]] bool colouredInitials() const noexcept { return coloured_initials_; }

  private:
    LibraryTreeView* view_;
    std::function<Presentation(const QModelIndex&)> presentation_;
    bool coloured_initials_{false};
};

} // namespace trackknife::ui
