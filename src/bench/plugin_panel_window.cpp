// SPDX-License-Identifier: GPL-3.0-only
#include "bench/plugin_panel_window.hpp"
#include "bench/plugin_panel_view.hpp"

#include <QCloseEvent>
#include <QDialogButtonBox>
#include <QHideEvent>
#include <QIcon>
#include <QKeySequence>
#include <QPushButton>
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

void PluginPanelWindow::setContent(PluginPanelView* content) {
    content->setParent(this);
    content->showInWindow();
    layout()->addWidget(content);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    buttons->setObjectName(QStringLiteral("bench-plugin-panel-window-buttons"));
    buttons->setContentsMargins(12, 6, 12, 12);
    auto* again = buttons->addButton(QStringLiteral("Ask again"), QDialogButtonBox::ResetRole);
    again->setObjectName(QStringLiteral("bench-plugin-panel-refresh"));
    again->setIcon(QIcon::fromTheme(QStringLiteral("view-refresh")));
    // Enter belongs to the panel's own fields.
    for (auto* button : buttons->buttons()) {
        if (auto* push = qobject_cast<QPushButton*>(button)) {
            push->setAutoDefault(false);
        }
    }
    connect(again, &QPushButton::clicked, content, &PluginPanelView::refreshRequested);
    connect(buttons, &QDialogButtonBox::rejected, this, &QWidget::close);
    layout()->addWidget(buttons);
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
