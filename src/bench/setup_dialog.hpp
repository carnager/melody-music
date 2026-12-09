// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "workspace/setup_session.hpp"

#include <QDialog>

class QDialogButtonBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;

namespace trackknife::bench {

// Melody's first start, drawn: the password the engines share, the engine
// holding the library -- this computer's, or one found on the network or
// typed -- and why none was found, when none was.
class SetupDialog final : public QDialog {
    Q_OBJECT

  public:
    explicit SetupDialog(std::unique_ptr<SetupSession> session, QWidget* parent = nullptr);

    [[nodiscard]] SetupSession& session() const { return *session_; }
    // Written, as chosen.
    void save() const;

  private:
    void refresh();
    void refreshStart();
    [[nodiscard]] QString chosen() const;

    std::unique_ptr<SetupSession> session_;
    QLineEdit* password_{nullptr};
    QListWidget* engines_{nullptr};
    QLabel* warning_{nullptr};
    QLineEdit* address_{nullptr};
    QPushButton* start_{nullptr};
};

} // namespace trackknife::bench
