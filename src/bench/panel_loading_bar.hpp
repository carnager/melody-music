// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <QPainter>
#include <QTimer>
#include <QWidget>

#include <algorithm>

namespace trackknife::bench {

// A thin accent stripe while a panel waits for its provider.
class PanelLoadingBar final : public QWidget {
  public:
    explicit PanelLoadingBar(QWidget* parent) : QWidget(parent) {
        setFixedHeight(2);
        timer_.setInterval(24);
        connect(&timer_, &QTimer::timeout, this, [this] {
            phase_ += 0.032;
            if (phase_ >= 1.0) {
                phase_ -= 1.0;
            }
            update();
        });
        hide();
    }
    void setActive(const bool active) {
        if (active_ == active) {
            return;
        }
        active_ = active;
        if (active_) {
            phase_ = 0.0;
            show();
            timer_.start();
        } else {
            timer_.stop();
            hide();
        }
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        if (!active_) {
            return;
        }
        QPainter painter{this};
        const auto accent = palette().color(QPalette::Highlight);
        auto track = accent;
        track.setAlphaF(0.18F);
        painter.fillRect(rect(), track);
        const double bar_width = std::max(36.0, width() * 0.32);
        const double x = (width() + bar_width) * phase_ - bar_width;
        painter.fillRect(QRectF{x, 0.0, bar_width, static_cast<double>(height())}, accent);
    }

  private:
    QTimer timer_{this};
    bool active_{false};
    double phase_{0.0};
};

} // namespace trackknife::bench
