// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <vector>

namespace trackknife::engine {
class RemoteFileWork;
struct ReplayGainItem;
} // namespace trackknife::engine

namespace trackknife::operations {
struct MetadataApplyResult;
}

namespace trackknife::bench {

struct MetadataPropertiesSource;
using MetadataPropertiesSourceReader =
    std::function<std::optional<MetadataPropertiesSource>(std::size_t)>;
using MetadataApplyObserver = std::function<void(const operations::MetadataApplyResult&)>;

// The selected tracks as the engine is asked to measure them, read from the
// window's list when a round starts.
using ReplayGainItemReader = std::function<std::vector<engine::ReplayGainItem>()>;

} // namespace trackknife::bench
