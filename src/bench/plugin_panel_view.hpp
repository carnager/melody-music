// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "workspace/plugins.hpp"

#include <QHash>
#include <QJsonObject>
#include <QPointer>
#include <QWidget>

class QLabel;
class QLineEdit;
class QToolButton;
class QVBoxLayout;

class QScrollArea;

namespace trackknife::bench {

class PanelLoadingBar;

// A plugin's side panel, as the Lyrics panel looks: its name and
// what it is about at the top, then the parts it answered, drawn by Melody --
// headings, paragraphs, items with their detail beneath and a link, images.
class PluginPanelView final : public QWidget {
    Q_OBJECT

  public:
    explicit PluginPanelView(const QString& label, QWidget* parent = nullptr);

    // A word in place of an answer: nothing playing, on its way, or why not.
    void showMessage(const QString& message);
    // `keep_place`: an answer about what it showed already -- asked again --
    // shown where it was scrolled to.
    void showContent(const PluginPanelContent& content, bool keep_place = false);
    // The panel's name at the top.
    void setLabel(const QString& label);
    // The line under the panel's name: what it was asked about.
    void setSubject(const QString& subject);
    // Its answer on the way and slow: what it shows dims, until the
    // answer takes its place.
    void showWaiting();
    // In a window of its own, whose title is its name: hides the redundant
    // heading when there is no subject, and lets the window host the refresh
    // button in its footer bar.
    void showInWindow();
    // Removes and returns the refresh button so a host window can place it in
    // its footer bar.
    [[nodiscard]] QToolButton* takeRefreshButton();
    // Whether it shows an answer -- kept while it is asked again.
    [[nodiscard]] bool hasContent() const noexcept { return has_content_; }
    // Every input's text as it stands, by its key.
    [[nodiscard]] QJsonObject inputs() const;
    // Forget local edits so the next plugin answer populates inputs afresh.
    void resetInputs();

  signals:
    void refreshRequested();
    void artistImageMenuRequested(const QUrl& source, const QPoint& position);
    // A button or a toggle pressed -- its action, or a toggle's
    // key, and its value ("on" or "off" for a toggle).
    void actionRequested(const QString& action, const QString& value);

  protected:
    void changeEvent(QEvent* event) override;

  private:
    void paintRefreshIcon();
    void clearParts();
    // What it shows now, held over it and faded out once the change
    // made in this turn of the event loop is drawn: one crossfade, not a
    // flash of an empty panel.
    void holdPicture();
    void dim(bool dimmed);
    // Its heading, shown unless in a window with nothing to say there.
    void showHeading();

    QWidget* heading_{nullptr};
    QLabel* name_{nullptr};
    QLabel* subject_{nullptr};
    QToolButton* refresh_{nullptr};
    PanelLoadingBar* loading_bar_{nullptr};
    bool in_window_{false};
    QScrollArea* scroll_{nullptr};
    QWidget* parts_{nullptr};
    QVBoxLayout* parts_layout_{nullptr};
    bool has_content_{false};
    QPointer<QWidget> held_;
    bool holding_{false};
    // The inputs shown, and what was typed in them -- kept over an
    // answer that gives the same value as the last, so typing survives the
    // panel being asked again; one the plugin changes takes the plugin's.
    QHash<QString, QLineEdit*> inputs_;
    QHash<QString, QString> typed_;
    QHash<QString, QString> given_;
};

} // namespace trackknife::bench
