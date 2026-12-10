// SPDX-License-Identifier: GPL-3.0-only
#include "bench/plugin_panel_window.hpp"
#include "bench/plugin_panel_view.hpp"
#include "uicommon/colour_mix.hpp"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QKeySequence>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QShortcut>
#include <QToolButton>
#include <QVBoxLayout>

#include <utility>

namespace trackknife::bench {
namespace {

class FooterDivider final : public QWidget {
  public:
    explicit FooterDivider(QWidget* parent) : QWidget(parent) { setFixedHeight(1); }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter{this};
        painter.fillRect(rect(), ui::mix(palette().color(QPalette::Window),
                                         palette().color(QPalette::WindowText), 0.14));
    }
};

} // namespace

PluginPanelWindow::PluginPanelWindow(const QString& title, QString key, QWidget* parent)
    : QWidget(parent, Qt::Window), key_(std::move(key)) {
    setWindowTitle(title);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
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
    auto* root = static_cast<QVBoxLayout*>(layout());
    root->addWidget(content, 1);
    root->addWidget(new FooterDivider(this));

    auto* footer = new QWidget(this);
    auto* footer_layout = new QHBoxLayout(footer);
    footer_layout->setContentsMargins(12, 8, 12, 10);
    footer_layout->setSpacing(8);

    if (auto* refresh = content->takeRefreshButton(); refresh != nullptr) {
        refresh->setParent(footer);
        refresh->setText(tr("Refresh"));
        refresh->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        refresh->setAutoRaise(true);
        refresh->show();
        footer_layout->addWidget(refresh, 0, Qt::AlignVCenter);
    }
    footer_layout->addStretch(1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, footer);
    buttons->setObjectName(QStringLiteral("bench-plugin-panel-window-buttons"));
    // Enter belongs to the panel's own fields.
    for (auto* button : buttons->buttons()) {
        if (auto* push = qobject_cast<QPushButton*>(button)) {
            push->setAutoDefault(false);
        }
    }
    connect(buttons, &QDialogButtonBox::rejected, this, &QWidget::close);
    footer_layout->addWidget(buttons);
    root->addWidget(footer);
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

} // namespace trackknife::bench
