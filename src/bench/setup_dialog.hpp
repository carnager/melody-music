// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "workspace/setup_session.hpp"

#include <QDialog>

class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QToolButton;
class QWidget;

namespace trackknife::bench {

// Melody's first start, drawn as the one question it asks: where the music
// is. The places it can be -- this computer, the engines found on the
// network, one typed -- each a row with its address beneath; an engine
// elsewhere chosen, its password asked for under the list, and checked
// with it on Start.
class SetupDialog final : public QDialog {
    Q_OBJECT

  public:
    explicit SetupDialog(std::unique_ptr<SetupSession> session, QWidget* parent = nullptr);

    [[nodiscard]] SetupSession& session() const { return *session_; }
    // Written, as chosen.
    void save() const;

  protected:
    // Return in the address adds it; it does not start.
    bool eventFilter(QObject* watched, QEvent* event) override;

  private:
    void refresh();
    // The password, for an engine elsewhere only.
    void refreshPassword();
    void addTyped();
    // Started: an engine elsewhere asked first whether it takes the
    // password, and what is wrong said beside it.
    void tryStart();
    void sayProblem(const QString& problem);
    [[nodiscard]] QString chosen() const;

    std::unique_ptr<SetupSession> session_;
    QListWidget* engines_{nullptr};
    QLabel* warning_{nullptr};
    QToolButton* by_address_{nullptr};
    QWidget* typed_row_{nullptr};
    QLineEdit* address_{nullptr};
    QWidget* password_row_{nullptr};
    QLabel* password_label_{nullptr};
    QLineEdit* password_{nullptr};
    QLabel* problem_{nullptr};
    QPushButton* start_{nullptr};
};

} // namespace trackknife::bench
