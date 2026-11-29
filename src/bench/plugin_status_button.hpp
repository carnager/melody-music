// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include <QAbstractButton>

namespace trackknife::bench {

// ADR-0363: a plugin's few words in the status bar -- as quiet as the
// labels beside them, a count after them in the accent, so that there is
// something new is seen without a badge shouting it.
class PluginStatusButton final : public QAbstractButton {
    Q_OBJECT

  public:
    explicit PluginStatusButton(QWidget* parent = nullptr);

    void setContent(const QString& text, int count);
    [[nodiscard]] int count() const noexcept { return count_; }
    [[nodiscard]] QSize sizeHint() const override;
    [[nodiscard]] QSize minimumSizeHint() const override { return sizeHint(); }

  protected:
    void paintEvent(QPaintEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;

  private:
    [[nodiscard]] QString countText() const;

    int count_{0};
    bool hovered_{false};
};

} // namespace trackknife::bench
