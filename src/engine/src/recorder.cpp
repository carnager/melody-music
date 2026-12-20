// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/recorder.hpp"

#include "trackknife/core/local_sources.hpp"
#include "trackknife/persistence/list_types.hpp"

#include <utility>

namespace trackknife::engine {

persistence::ListItem listened_item(const audio::TrackSource& source) {
    persistence::ListItem item;
    item.source_reference = source.raw_path;
    // The file as it is now: listening history and resume are kept by what
    // was played, and the store refuses a source it cannot identify -- which,
    // without this, was every one: the engine recorded no listen at all.
    if (auto revision = core::observe_local_source_revision(source.raw_path)) {
        item.source_revision = *revision;
    }
    if (source.selection.stream_index || source.selection.subsong_index) {
        item.source_selection = persistence::ListItemSourceSelection{
            source.selection.stream_index, source.selection.subsong_index};
    }
    if (source.segment) {
        item.segment =
            persistence::ListItemSegment{source.segment->start_sample, source.segment->end_sample};
    }
    return item;
}

Recorder::Recorder(Player& player, Workspace& workspace, const std::chrono::milliseconds interval,
                   Listened listened)
    : player_(&player), workspace_(&workspace), interval_(interval),
      listened_(std::move(listened)) {}

void Recorder::drain(const std::int64_t monotonic_ms, const std::int64_t wall_ms) {
    const auto observations = player_->observe(monotonic_ms);

    if (observations.listened_entry) {
        auto item = listened_item(observations.listened_source);
        // A listen that cannot be attributed is dropped rather than recorded
        // against nothing: the store refuses an unqualified source, and
        // forcing one would invent a play count for a file it cannot name.
        if (workspace_->record_local_listen(item, core::StableId::random(), wall_ms) && listened_) {
            listened_(item.source_reference);
        }
    }

    if (observations.resume_entry) {
        auto item = listened_item(observations.resume_source);
        if (auto key = workspace_->local_listening_key(item)) {
            static_cast<void>(
                workspace_->save_local_resume(*key, observations.resume_position_ms, wall_ms));
        }
    }
}

void Recorder::start() {
    worker_.start(interval_, [this, started = std::chrono::steady_clock::time_point{}]() mutable {
        // Count listening with a monotonic clock. Only timestamps follow wall time.
        using namespace std::chrono;
        const auto now = steady_clock::now();
        if (started == steady_clock::time_point{}) {
            started = now;
        }
        drain(duration_cast<milliseconds>(now - started).count(),
              duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
    });
}

} // namespace trackknife::engine
