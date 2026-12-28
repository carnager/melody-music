// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "bench/engine_key.hpp"

#include <QStringList>
#include <QTreeWidget>

#include <functional>
#include <vector>

class QDropEvent;

namespace trackknife::bench {

// The playlists, whether open in this window or not: the library's, drawn as
// its rows are, then every other engine's under a heading that folds. A list
// is shown by choosing it, and tracks dropped on one are added to it.
class ListsPanel final : public QTreeWidget {
    Q_OBJECT

  public:
    struct List {
        QString id;
        QString name;
        bool saved{false};
        bool open{false};
        bool dirty{false};
        bool playing{false};
        // Unknown: -1.
        int tracks{-1};
    };
    struct Group {
        QString name;
        EngineKey engine;
        std::vector<List> lists;
        // Said in place of lists when there are none: an engine away, say.
        QString note;
    };
    explicit ListsPanel(QWidget* parent = nullptr);

    // Everything anew. A group without a name has no heading.
    void present(const std::vector<Group>& groups, const QString& current_id);
    // The engines whose lists are folded away, by key.
    void setFolded(const QStringList& engines) { folded_ = engines; }

    // Whether a drop on a list is taken, and on Drop, taking it.
    using DropHandler =
        std::function<bool(QDropEvent*, const EngineKey& engine, const QString& id)>;
    void setDropHandler(DropHandler handler) { drop_handler_ = std::move(handler); }

    // For the window and tests: the list under a row.
    [[nodiscard]] static QString idOf(const QTreeWidgetItem* item);
    [[nodiscard]] static EngineKey engineOf(const QTreeWidgetItem* item);
    // Only the lists whose name holds `text`, folded away or not; empty, all.
    void setFilter(const QString& text);

  signals:
    void listChosen(const trackknife::ui::EngineKey& engine, const QString& id);
    void foldedChanged(const QStringList& engines);

  protected:
    void changeEvent(QEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

  private:
    bool offer(QDropEvent* event);
    [[nodiscard]] static bool isHeading(const QTreeWidgetItem* item);
    void headingFolded(QTreeWidgetItem* heading, bool folded);
    void refreshPaletteColors();

    DropHandler drop_handler_;
    bool presenting_{false};
    QString filter_;
    QStringList folded_;
};

} // namespace trackknife::bench
