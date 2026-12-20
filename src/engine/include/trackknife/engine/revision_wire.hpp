// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "trackknife/core/local_sources.hpp"
#include "trackknife/protocol/message.hpp"

#include <optional>

namespace trackknife::engine::wire {

// File work, query snapshots and history use a five-element array.
[[nodiscard]] protocol::Json encode(const core::LocalSourceRevision& revision);
[[nodiscard]] core::Result<core::LocalSourceRevision> decode_revision(const protocol::Json& value);

// Track descriptions and move lookups use named fields.
[[nodiscard]] protocol::Json describe_revision(const core::LocalSourceRevision& revision);
[[nodiscard]] std::optional<core::LocalSourceRevision>
described_revision(const protocol::Json& value);

} // namespace trackknife::engine::wire
