// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/operations/metadata_apply.hpp"

#include "trackknife/core/local_sources.hpp"
#include "trackknife/operations/artwork_apply.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <mutex>
#include <ranges>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace trackknife::operations {
namespace {

constexpr std::size_t maximum_apply_parallelism = 8U;

[[nodiscard]] core::Error apply_error(const core::ErrorCode code, std::string message,
                                      const std::string& raw_path = {}) {
    core::Error result{.code = code, .message = std::move(message), .context = {}};
    if (!raw_path.empty()) {
        result.context.push_back({.key = "source", .value = core::escape_raw_path(raw_path)});
    }
    return result;
}

using State = MetadataApplySourceState;

void finish(auto& item, auto committed) {
    if (committed) {
        item.state = State::committed;
        item.commit = std::move(*committed);
    } else {
        item.issue = std::move(committed.error());
        item.state =
            item.issue->code == core::ErrorCode::cancelled ? State::cancelled : State::failed;
    }
}

template <typename Source>
std::vector<MetadataApplySourceResult>
apply_sources(const std::vector<Source>& sources, std::string Source::* path, const auto& committer,
              const MetadataApplyProgressCallback& progress,
              const core::CancellationToken& cancellation, const MetadataApplyOptions& options,
              std::string_view cancelled_message) {
    std::vector<MetadataApplySourceResult> results(sources.size());
    for (std::size_t index = 0U; index < sources.size(); ++index) {
        results[index].source_index = index;
        results[index].raw_path = sources[index].*path;
    }

    std::mutex progress_mutex;
    std::size_t completed = 0U;
    const auto report = [&](const MetadataApplySourceResult& item) {
        if (!progress) {
            return;
        }
        // Count and deliver under the same lock so a late worker cannot
        // send a stale total after a newer progress update.
        std::scoped_lock lock{progress_mutex};
        if (item.state != State::running) {
            ++completed;
        }
        progress({.source_index = item.source_index,
                  .raw_path = item.raw_path,
                  .state = item.state,
                  .completed_sources = completed,
                  .total_sources = sources.size(),
                  .issue = item.issue});
    };
    std::atomic_size_t next{0U};
    const auto worker = [&] {
        while (!cancellation.is_cancellation_requested()) {
            const auto index = next.fetch_add(1U, std::memory_order_relaxed);
            if (index >= sources.size() || cancellation.is_cancellation_requested()) {
                return;
            }
            auto& item = results[index];
            item.state = State::running;
            report(item);
            finish(item, committer(sources[index], cancellation));
            report(item);
        }
    };
    {
        const auto count = std::min(options.maximum_parallelism, sources.size());
        std::vector<std::jthread> workers;
        workers.reserve(count);
        for (std::size_t index = 0U; index < count; ++index) {
            workers.emplace_back(worker);
        }
    }
    for (auto& item : results) {
        if (item.state == State::pending) {
            item.state = State::cancelled;
            item.issue = apply_error(core::ErrorCode::cancelled, std::string{cancelled_message},
                                     item.raw_path);
            report(item);
        }
    }
    return results;
}

} // namespace

std::size_t MetadataApplyResult::committed_source_count() const noexcept {
    return static_cast<std::size_t>(std::ranges::count(sources, MetadataApplySourceState::committed,
                                                       &MetadataApplySourceResult::state));
}

std::size_t MetadataApplyResult::failed_source_count() const noexcept {
    return static_cast<std::size_t>(std::ranges::count(sources, MetadataApplySourceState::failed,
                                                       &MetadataApplySourceResult::state));
}

std::size_t MetadataApplyResult::cancelled_source_count() const noexcept {
    return static_cast<std::size_t>(std::ranges::count(sources, MetadataApplySourceState::cancelled,
                                                       &MetadataApplySourceResult::state));
}

core::Result<MetadataApplyResult> apply_metadata_write_plan(
    const metadata::MetadataWritePlan& plan, const MetadataApplySourceCommitter& committer,
    const CueSheetApplyCommitter& cue_committer,
    const LoudnessSidecarApplyCommitter& sidecar_committer,
    const MetadataApplyProgressCallback& progress, const core::CancellationToken& cancellation,
    const MetadataApplyOptions& options) {
    if (!plan.ready() || !committer || (!plan.cue_sheets.empty() && !cue_committer) ||
        (!plan.sidecars.empty() && !sidecar_committer) || options.maximum_parallelism == 0U ||
        options.maximum_parallelism > maximum_apply_parallelism) {
        return std::unexpected(apply_error(
            core::ErrorCode::invalid_argument,
            "metadata Apply requires an entirely ready plan, committers, and 1–8 workers"));
    }

    MetadataApplyResult result;
    result.sources = apply_sources(plan.sources, &metadata::MetadataWritePlanSource::raw_path,
                                   committer, progress, cancellation, options,
                                   "metadata Apply was cancelled before this source started");
    // CUE sheets commit after the tag sources, sequentially —
    // each sheet is one independent revision-gated atomic rewrite.
    result.cue_sheets.reserve(plan.cue_sheets.size());
    for (const auto& sheet : plan.cue_sheets) {
        CueReplayGainApplyOutcome outcome{
            .raw_cue_path = sheet.raw_cue_path,
            .state = MetadataApplySourceState::pending,
            .commit = std::nullopt,
            .issue = std::nullopt,
        };
        if (cancellation.is_cancellation_requested()) {
            outcome.state = MetadataApplySourceState::cancelled;
            outcome.issue = apply_error(
                core::ErrorCode::cancelled,
                "metadata Apply was cancelled before this CUE sheet started", sheet.raw_cue_path);
        } else {
            finish(outcome, cue_committer(sheet, cancellation));
        }
        result.cue_sheets.push_back(std::move(outcome));
    }

    // Loudness sidecars commit after the sheets, each one an
    // independent revision-gated atomic merge.
    result.sidecars.reserve(plan.sidecars.size());
    for (const auto& sidecar : plan.sidecars) {
        LoudnessSidecarApplyOutcome outcome{
            .raw_audio_path = sidecar.raw_audio_path,
            .state = MetadataApplySourceState::pending,
            .commit = std::nullopt,
            .issue = std::nullopt,
        };
        if (cancellation.is_cancellation_requested()) {
            outcome.state = MetadataApplySourceState::cancelled;
            outcome.issue = apply_error(core::ErrorCode::cancelled,
                                        "metadata Apply was cancelled before this sidecar started",
                                        sidecar.raw_audio_path);
        } else {
            finish(outcome, sidecar_committer(sidecar, cancellation));
        }
        result.sidecars.push_back(std::move(outcome));
    }

    result.cancellation_requested =
        cancellation.is_cancellation_requested() || result.cancelled_source_count() > 0U;
    return result;
}

core::Result<ArtworkApplyResult> apply_artwork_write_plan(
    const metadata::ArtworkWritePlan& plan, const ArtworkApplySourceCommitter& committer,
    const MetadataApplyProgressCallback& progress, const core::CancellationToken& cancellation,
    const MetadataApplyOptions& options) {
    if (!plan.ready() || !committer || options.maximum_parallelism == 0U ||
        options.maximum_parallelism > maximum_apply_parallelism) {
        return std::unexpected(apply_error(
            core::ErrorCode::invalid_argument,
            "artwork Apply requires an entirely ready plan, a committer, and 1–8 workers"));
    }

    std::unordered_set<std::string_view> paths;
    paths.reserve(plan.sources.size());
    for (const auto& source : plan.sources) {
        if (!paths.insert(source.raw_media_path).second) {
            return std::unexpected(apply_error(core::ErrorCode::invalid_argument,
                                               "artwork Apply requires one atomic plan per file",
                                               source.raw_media_path));
        }
    }
    ArtworkApplyResult result;
    result.sources = apply_sources(plan.sources, &metadata::ArtworkWritePlanSource::raw_media_path,
                                   committer, progress, cancellation, options,
                                   "artwork Apply was cancelled before this source started");
    result.cancellation_requested =
        cancellation.is_cancellation_requested() || result.cancelled_source_count() > 0U;
    return result;
}

} // namespace trackknife::operations
