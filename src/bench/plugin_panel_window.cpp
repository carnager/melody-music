// SPDX-License-Identifier: GPL-3.0-only
#include "bench/plugin_panel_window.hpp"

#include <QCloseEvent>
#include <QHideEvent>
#include <QKeySequence>
#include <QSettings>
#include <QShortcut>
#include <QVBoxLayout>

#include <utility>

namespace trackknife::bench {

PluginPanelWindow::PluginPanelWindow(const QString& title, QString key, QWidget* parent)
    : QWidget(parent, Qt::Window), key_(std::move(key)) {
    setWindowTitle(title);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    if (!restoreGeometry(QSettings{}.value(key_ + QStringLiteral("/geometry")).toByteArray())) {
        resize(520, 680);
    }
    // Escape puts it away, as a dialog's does.
    auto* away = new QShortcut(QKeySequence{Qt::Key_Escape}, this);
    connect(away, &QShortcut::activated, this, &QWidget::close);
}

void PluginPanelWindow::setContent(QWidget* content) {
    content->setParent(this);
    layout()->addWidget(content);
}

void PluginPanelWindow::bringForward() {
    show();
    if (isMinimized()) {
        showNormal();
    }
    raise();
    activateWindow();
}

void PluginPanelWindow::hideEvent(QHideEvent* event) {
    QWidget::hideEvent(event);
    if (!event->spontaneous()) {
        QSettings{}.setValue(key_ + QStringLiteral("/geometry"), saveGeometry());
        emit closed();
    }
}

void PluginPanelWindow::closeEvent(QCloseEvent* event) {
    QSettings{}.setValue(key_ + QStringLiteral("/geometry"), saveGeometry());
    QWidget::closeEvent(event);
}

} // namespace trackknife::bench
