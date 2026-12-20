// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "trackknife/engine/interruptible_pause.hpp"

#include <chrono>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace trackknife::engine {

// One independent worker per service. Run immediately and wait between
// rounds. Declare it last so it joins before the state its callback uses
// is destroyed. Only the owner starts and stops it, never the callback.
class PeriodicWorker final {
  public:
    ~PeriodicWorker() { stop(); }

    void start(std::chrono::milliseconds interval, std::function<void()> tick) {
        const std::lock_guard guard{mutex_};
        if (thread_.joinable()) {
            return;
        }
        pause_.reset();
        thread_ = std::jthread{[this, interval, tick = std::move(tick)](std::stop_token stop) {
            while (!stop.stop_requested()) {
                tick();
                if (!pause_.wait(interval)) {
                    break;
                }
            }
        }};
    }

    // The playback store writes its final position once per run.
    bool stop() {
        const std::lock_guard guard{mutex_};
        if (!thread_.joinable()) {
            return false;
        }
        thread_.request_stop();
        pause_.interrupt();
        thread_.join();
        return true;
    }

  private:
    std::mutex mutex_;
    InterruptiblePause pause_;
    std::jthread thread_;
};

} // namespace trackknife::engine
