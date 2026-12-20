// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/cancellation.hpp"

#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>

#include <atomic>
#include <cstddef>
#include <memory>
#include <utility>

namespace trackknife::bench {

// The footer polls just the counts. Per-file issues travel in the final
// result. Each job owns its counters so late updates cannot affect a retry.
struct ApplyProgress {
    explicit ApplyProgress(std::size_t count) : total(count) {}
    std::atomic_size_t completed{0U};
    std::atomic_size_t total;
};

template <class Result>
void runApply(QFutureWatcher<std::shared_ptr<Result>>& watcher, auto plan, auto apply,
              std::shared_ptr<ApplyProgress> progress, core::CancellationToken cancellation) {
    watcher.setFuture(QtConcurrent::run(
        [plan = std::move(plan), apply = std::move(apply), progress, cancellation] {
            const auto report = [progress](const auto& update) {
                if (update.source_index < progress->total.load()) {
                    progress->completed.store(update.completed_sources);
                }
            };
            return std::make_shared<Result>(apply(*plan, report, cancellation));
        }));
}

} // namespace trackknife::bench
