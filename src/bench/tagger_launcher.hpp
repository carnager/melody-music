// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "bench/remote_engines.hpp"
#include "trackknife/core/cancellation.hpp"

#include <QWidget>

#include <optional>
#include <string>
#include <vector>

class QLabel;
class QPushButton;
class QProgressBar;

namespace trackknife::bench {

class PresetService;
struct TaggerFiles;

// A file picker when started without a selection, and progress while the
// engine walks a folder. Each editor is an independent top-level window.
class TaggerLauncher final : public QWidget {
    Q_OBJECT
  public:
    explicit TaggerLauncher(PresetService& presets);
    void openFiles(std::vector<std::string> paths, std::optional<RemoteEngineSetting> remote = {});

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

  private:
    void busy(bool opening);
    void edit(TaggerFiles files);
    void chooseRemoteFolder(const RemoteEngineSetting& remote);
    PresetService& presets_;
    QLabel* status_;
    QWidget* choices_;
    QProgressBar* progress_;
    QPushButton* cancel_;
    QPushButton* retry_;
    std::optional<core::CancellationSource> pending_;
};

} // namespace trackknife::bench
