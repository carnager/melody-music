// SPDX-License-Identifier: GPL-3.0-only

#include "bench/dialog_helpers.hpp"
#include "uicommon/colour_mix.hpp"

#include <QAbstractButton>
#include <QEvent>
#include <QHideEvent>
#include <QInputDialog>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>
#include <QWidget>

#include <utility>

namespace trackknife::bench {
namespace {

class HairlineRule final : public QWidget {
  public:
    explicit HairlineRule(QWidget* parent) : QWidget(parent) { setFixedHeight(1); }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter{this};
        painter.fillRect(rect(), ui::mix(palette().color(QPalette::Window),
                                         palette().color(QPalette::WindowText), 0.14));
    }
};

class GeometrySaver final : public QObject {
  public:
    GeometrySaver(QDialog* dialog, QString key)
        : QObject(dialog), dialog_(dialog), key_(std::move(key)) {
        dialog_->installEventFilter(this);
    }

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (watched == dialog_ && event->type() == QEvent::Hide &&
            !static_cast<const QHideEvent*>(event)->spontaneous()) {
            QSettings{}.setValue(key_, dialog_->saveGeometry());
        }
        return QObject::eventFilter(watched, event);
    }

  private:
    QDialog* dialog_{nullptr};
    QString key_;
};

} // namespace

QWidget* makeHairlineRule(QWidget* parent) { return new HairlineRule(parent); }

ErrorBanner::ErrorBanner(QWidget* parent) : QLabel(parent) {
    setWordWrap(true);
    setContentsMargins(10, 6, 10, 6);
}

void ErrorBanner::paintEvent(QPaintEvent* event) {
    if (!text().isEmpty()) {
        QPainter painter{this};
        painter.setRenderHint(QPainter::Antialiasing);
        const auto window = palette().color(QPalette::Window);
        const QColor danger{205, 65, 65};
        painter.setPen(QPen{ui::mix(window, danger, 0.45), 1.0});
        painter.setBrush(ui::mix(window, danger, 0.10));
        painter.drawRoundedRect(QRectF{rect()}.adjusted(0.5, 0.5, -0.5, -0.5), 6.0, 6.0);
    }
    QLabel::paintEvent(event);
}

SectionCard::SectionCard(const QString& title, QWidget* parent) : QWidget(parent) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(8);
    title_ = new QLabel(title, this);
    title_->setTextFormat(Qt::PlainText);
    auto font = title_->font();
    font.setWeight(QFont::DemiBold);
    title_->setFont(font);
    title_->setVisible(!title.isEmpty());
    root->addWidget(title_);
    body_ = new QVBoxLayout;
    body_->setContentsMargins(0, 0, 0, 0);
    body_->setSpacing(8);
    root->addLayout(body_, 1);
}

void SectionCard::setTitle(const QString& title) {
    title_->setText(title);
    title_->setVisible(!title.isEmpty());
}

void SectionCard::paintEvent(QPaintEvent*) {
    QPainter painter{this};
    painter.setRenderHint(QPainter::Antialiasing);
    const auto window = palette().color(QPalette::Window);
    const auto ink = palette().color(QPalette::WindowText);
    painter.setPen(QPen{ui::mix(window, ink, 0.12), 1.0});
    painter.setBrush(ui::mix(window, ink, 0.03));
    painter.drawRoundedRect(QRectF{rect()}.adjusted(0.5, 0.5, -0.5, -0.5), 8.0, 8.0);
}

void rememberDialogGeometry(QDialog* dialog, const QString& settings_key,
                            const QSize default_size) {
    if (dialog == nullptr || settings_key.isEmpty()) {
        return;
    }
    const auto geometry_key = settings_key + QStringLiteral("/geometry");
    const auto saved = QSettings{}.value(geometry_key).toByteArray();
    if (saved.isEmpty() || !dialog->restoreGeometry(saved)) {
        dialog->resize(default_size);
    }
    new GeometrySaver(dialog, geometry_key);
}

void disableAutoDefault(QDialog* dialog) {
    if (dialog == nullptr) {
        return;
    }
    for (auto* button : dialog->findChildren<QPushButton*>()) {
        if (!button->isDefault()) {
            button->setAutoDefault(false);
        }
    }
}

QWidget* makeDialogHeader(const QString& title, const QString& subtitle, QWidget* parent) {
    auto* container = new QWidget(parent);
    auto* layout = new QVBoxLayout(container);
    layout->setContentsMargins(0, 0, 0, 2);
    layout->setSpacing(2);
    auto* heading = new QLabel(title, container);
    heading->setTextFormat(Qt::PlainText);
    heading->setWordWrap(true);
    auto font = heading->font();
    font.setWeight(QFont::DemiBold);
    font.setPointSizeF(font.pointSizeF() * 1.12);
    heading->setFont(font);
    layout->addWidget(heading);
    if (!subtitle.isEmpty()) {
        auto* detail = new QLabel(subtitle, container);
        detail->setTextFormat(Qt::PlainText);
        detail->setWordWrap(true);
        detail->setForegroundRole(QPalette::PlaceholderText);
        layout->addWidget(detail);
    }
    return container;
}

void confirmDialog(QWidget* parent, const QString& title, const QString& text,
                   const QString& confirm_label, std::function<void()> on_confirmed,
                   const QMessageBox::Icon icon, const QString& informative_text,
                   const QString& object_name, const QMessageBox::StandardButton confirm_button,
                   const QMessageBox::StandardButton cancel_button) {
    auto* box = new QMessageBox(icon, title, text, confirm_button | cancel_button, parent);
    box->setWindowModality(Qt::WindowModal);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setOption(QMessageBox::Option::DontUseNativeDialog);
    if (!object_name.isEmpty()) {
        box->setObjectName(object_name);
    }
    if (!informative_text.isEmpty()) {
        box->setInformativeText(informative_text);
    }
    if (!confirm_label.isEmpty()) {
        if (auto* button = box->button(confirm_button); button != nullptr) {
            button->setText(confirm_label);
        }
    }
    box->setDefaultButton(cancel_button);
    box->setEscapeButton(cancel_button);
    QObject* receiver =
        parent != nullptr ? static_cast<QObject*>(parent) : static_cast<QObject*>(box);
    QObject::connect(box, &QDialog::finished, receiver,
                     [confirm_button, on_confirmed = std::move(on_confirmed)](const int result) {
                         if (result == static_cast<int>(confirm_button) && on_confirmed) {
                             on_confirmed();
                         }
                     });
    box->open();
}

void promptTextDialog(QWidget* parent, const QString& title, const QString& label,
                      const QString& initial_text, std::function<void(const QString&)> on_accepted,
                      const QLineEdit::EchoMode mode) {
    auto* dialog = new QInputDialog(parent);
    dialog->setWindowTitle(title);
    dialog->setLabelText(label);
    dialog->setTextValue(initial_text);
    dialog->setTextEchoMode(mode);
    dialog->setWindowModality(Qt::WindowModal);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    QObject* receiver =
        parent != nullptr ? static_cast<QObject*>(parent) : static_cast<QObject*>(dialog);
    QObject::connect(dialog, &QDialog::accepted, receiver,
                     [dialog, on_accepted = std::move(on_accepted)] {
                         if (on_accepted) {
                             on_accepted(dialog->textValue());
                         }
                     });
    dialog->open();
}

void promptIntDialog(QWidget* parent, const QString& title, const QString& label, const int value,
                     const int minimum, const int maximum, const int step,
                     std::function<void(int)> on_accepted) {
    auto* dialog = new QInputDialog(parent);
    dialog->setWindowTitle(title);
    dialog->setLabelText(label);
    dialog->setInputMode(QInputDialog::IntInput);
    dialog->setIntRange(minimum, maximum);
    dialog->setIntStep(step);
    dialog->setIntValue(value);
    dialog->setWindowModality(Qt::WindowModal);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    QObject* receiver =
        parent != nullptr ? static_cast<QObject*>(parent) : static_cast<QObject*>(dialog);
    QObject::connect(dialog, &QDialog::accepted, receiver,
                     [dialog, on_accepted = std::move(on_accepted)] {
                         if (on_accepted) {
                             on_accepted(dialog->intValue());
                         }
                     });
    dialog->open();
}

} // namespace trackknife::bench
