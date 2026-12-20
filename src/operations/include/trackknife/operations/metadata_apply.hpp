// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/cancellation.hpp"
#include "trackknife/core/error.hpp"
#include "trackknife/core/result.hpp"
#include "trackknife/metadata/write_plan.hpp"
#include "trackknife/operations/cue_replay_gain_apply.hpp"
#include "trackknife/operations/loudness_sidecar_apply.hpp"
#include "trackknife/operations/metadata_commit.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace trackknife::operations {

enum class MetadataApplySourceState : std::uint8_t {
    pending,
    running,
    committed,
    failed,
    cancelled,
};

struct MetadataApplySourceResult {
    std::size_t source_index{0U};
    std::string raw_path;
    MetadataApplySourceState state{MetadataApplySourceState::pending};
    std::optional<MetadataCommitResult> commit;
    std::optional<core::Error> issue;

    friend bool operator==(const MetadataApplySourceResult&,
                           const MetadataApplySourceResult&) = default;
};

struct MetadataApplyProgress {
    std::size_t source_index{0U};
    std::string raw_path;
    MetadataApplySourceState state{MetadataApplySourceState::pending};
    std::size_t completed_sources{0U};
    std::size_t total_sources{0U};
    std::optional<core::Error> issue;

    friend bool operator==(const MetadataApplyProgress&, const MetadataApplyProgress&) = default;
};

// Outcome of one CUE sheet's ReplayGain rewrite, applied
// alongside the tag sources of the same plan.
struct CueReplayGainApplyOutcome {
    std::string raw_cue_path;
    MetadataApplySourceState state{MetadataApplySourceState::pending};
    std::optional<CueReplayGainCommitResult> commit;
    std::optional<core::Error> issue;

    friend bool operator==(const CueReplayGainApplyOutcome&,
                           const CueReplayGainApplyOutcome&) = default;
};

// Outcome of one loudness-sidecar merge, applied alongside
// the tag sources and CUE sheets of the same plan.
struct LoudnessSidecarApplyOutcome {
    std::string raw_audio_path;
    MetadataApplySourceState state{MetadataApplySourceState::pending};
    std::optional<LoudnessSidecarCommitResult> commit;
    std::optional<core::Error> issue;

    friend bool operator==(const LoudnessSidecarApplyOutcome&,
                           const LoudnessSidecarApplyOutcome&) = default;
};

struct MetadataApplyResult {
    std::vector<MetadataApplySourceResult> sources;
    std::vector<CueReplayGainApplyOutcome> cue_sheets{};
    std::vector<LoudnessSidecarApplyOutcome> sidecars{};
    bool cancellation_requested{false};

    [[nodiscard]] std::size_t committed_source_count() const noexcept;
    [[nodiscard]] std::size_t failed_source_count() const noexcept;
    [[nodiscard]] std::size_t cancelled_source_count() const noexcept;

    // Complete a partial result in plan order when no more files can start.
    void cancel_remaining(const metadata::MetadataWritePlan& plan);

    friend bool operator==(const MetadataApplyResult&, const MetadataApplyResult&) = default;
};

struct MetadataApplyOptions {
    // Independent native-FLAC sources may prepare in parallel, while each
    // source retains the commit executor's physical/advisory serialization.
    std::size_t maximum_parallelism{2U};
};

using MetadataApplySourceCommitter = std::function<core::Result<MetadataCommitResult>(
    const metadata::MetadataWritePlanSource&, const core::CancellationToken&)>;
// Carrier commits are journaled too, so the caller owns their
// journal and dependent-state wiring exactly like the tag committer's.
using CueSheetApplyCommitter = std::function<core::Result<CueReplayGainCommitResult>(
    const metadata::MetadataWritePlanCueSheet&, const core::CancellationToken&)>;
using LoudnessSidecarApplyCommitter = std::function<core::Result<LoudnessSidecarCommitResult>(
    const metadata::MetadataWritePlanSidecar&, const core::CancellationToken&)>;
using MetadataApplyProgressCallback = std::function<void(const MetadataApplyProgress&)>;

// Applies an entirely ready immutable plan on a bounded worker pool. Runtime
// failures are per-source results: unrelated successful publications remain
// committed. Cancellation stops admission of new sources; a source already
// past its atomic publication boundary is allowed to finish coherently. The
// committer may be invoked concurrently and the progress callback is serialized.
[[nodiscard]] core::Result<MetadataApplyResult> apply_metadata_write_plan(
    const metadata::MetadataWritePlan& plan, const MetadataApplySourceCommitter& committer,
    const CueSheetApplyCommitter& cue_committer,
    const LoudnessSidecarApplyCommitter& sidecar_committer,
    const MetadataApplyProgressCallback& progress = {},
    const core::CancellationToken& cancellation = {}, const MetadataApplyOptions& options = {});

} // namespace trackknife::operations
