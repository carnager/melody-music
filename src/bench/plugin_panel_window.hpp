// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <QString>
#include <QWidget>

namespace trackknife::bench {

// ADR-0366: a plugin's panel in a window of its own -- opened when it is
// wanted, not among the side panels -- its size and place kept.
class PluginPanelWindow final : public QWidget {
    Q_OBJECT

  public:
    // `key`: where its geometry is kept, as a side panel's width is.
    PluginPanelWindow(const QString& title, QString key, QWidget* parent);

    void setContent(QWidget* content);
    // Shown, in front, and given the keyboard.
    void bringForward();

  signals:
    void closed();

  protected:
    void hideEvent(QHideEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

  private:
    QString key_;
};

} // namespace trackknife::bench
