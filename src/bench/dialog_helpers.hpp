// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QSize>
#include <QString>

#include <functional>
#include <utility>

class QVBoxLayout;
class QWidget;

namespace trackknife::bench {

// A 1px palette-reactive horizontal divider line.
[[nodiscard]] QWidget* makeHairlineRule(QWidget* parent);

// A QLabel styled as a subtle rounded error/warning banner that reacts to
// light/dark palette changes. Works drop-in anywhere a QLabel* is expected.
class ErrorBanner final : public QLabel {
  public:
    explicit ErrorBanner(QWidget* parent = nullptr);

  protected:
    void paintEvent(QPaintEvent* event) override;
};

// A subtle rounded card with an optional semibold heading, replacing heavy
// QGroupBox frames across Settings and dialogs.
class SectionCard final : public QWidget {
  public:
    explicit SectionCard(const QString& title = {}, QWidget* parent = nullptr);

    void setTitle(const QString& title);
    [[nodiscard]] QVBoxLayout* bodyLayout() const noexcept { return body_; }

  protected:
    void paintEvent(QPaintEvent* event) override;

  private:
    QLabel* title_{nullptr};
    QVBoxLayout* body_{nullptr};
};

// Restores saved dialog geometry (or resizes to `default_size` when none is saved)
// and persists geometry when the dialog hides.
void rememberDialogGeometry(QDialog* dialog, const QString& settings_key, QSize default_size);

// Clears autoDefault on every non-default QPushButton inside `dialog`, so pressing
// Enter in text fields does not trigger stray buttons.
void disableAutoDefault(QDialog* dialog);

// Builds a consistent dialog header (semibold title + optional quiet subtitle)
// without inline HTML styling.
[[nodiscard]] QWidget* makeDialogHeader(const QString& title, const QString& subtitle,
                                        QWidget* parent);

// Opens a window-modal, non-blocking confirmation box (`WA_DeleteOnClose` + `open()`),
// invoking `on_confirmed` if the user chooses `confirm_button`.
void confirmDialog(QWidget* parent, const QString& title, const QString& text,
                   const QString& confirm_label, std::function<void()> on_confirmed,
                   QMessageBox::Icon icon = QMessageBox::Question,
                   const QString& informative_text = {}, const QString& object_name = {},
                   QMessageBox::StandardButton confirm_button = QMessageBox::Yes,
                   QMessageBox::StandardButton cancel_button = QMessageBox::No);

// Opens a window-modal, non-blocking text prompt (`QInputDialog` + `WA_DeleteOnClose` + `open()`),
// invoking `on_accepted` with the entered string when accepted.
void promptTextDialog(QWidget* parent, const QString& title, const QString& label,
                      const QString& initial_text, std::function<void(const QString&)> on_accepted,
                      QLineEdit::EchoMode mode = QLineEdit::Normal);

// Opens a window-modal, non-blocking integer prompt (`QInputDialog` + `WA_DeleteOnClose` +
// `open()`), invoking `on_accepted` with the entered value when accepted.
void promptIntDialog(QWidget* parent, const QString& title, const QString& label, int value,
                     int minimum, int maximum, int step, std::function<void(int)> on_accepted);

// Raises an existing modeless dialog or creates and shows a new one.
template <typename Dialog, typename Factory>
Dialog* presentDialog(QPointer<Dialog>& slot, Factory&& factory) {
    if (slot) {
        slot->show();
        if (slot->isMinimized()) {
            slot->showNormal();
        }
        slot->raise();
        slot->activateWindow();
        return slot.data();
    }
    auto* dialog = std::forward<Factory>(factory)();
    slot = dialog;
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
    return dialog;
}

} // namespace trackknife::bench
