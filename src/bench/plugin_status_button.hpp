// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "workspace/plugins.hpp"

#include <QAbstractButton>

namespace trackknife::bench {

class Workspace;

// A plugin's few words in the status bar -- as quiet as the
// labels beside them, a count after them in the accent, so that there is
// something new is seen without a badge shouting it.
class PluginStatusButton final : public QAbstractButton {
    Q_OBJECT

  public:
    PluginStatusButton(Workspace& workspace, const Plugin& plugin, const PluginStatus& status,
                       QJsonObject settings, QWidget* parent);

    void refresh();
    [[nodiscard]] const QString& pluginName() const noexcept { return program_.name; }
    [[nodiscard]] int count() const noexcept { return count_; }
    [[nodiscard]] QSize sizeHint() const override;
    [[nodiscard]] QSize minimumSizeHint() const override { return sizeHint(); }

  signals:
    void visibilityChanged();

  protected:
    void paintEvent(QPaintEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;

  private:
    [[nodiscard]] QString countText() const;

    void setContent(const QString& text, int count);
    void showOutcome(const PluginOutcome& outcome);

    Workspace& workspace_;
    PluginProgram program_;
    PluginStatus status_;
    QJsonObject settings_;
    bool running_{false};
    bool again_{false};
    int count_{0};
    bool hovered_{false};
};

} // namespace trackknife::bench
