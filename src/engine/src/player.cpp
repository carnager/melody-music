// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/player.hpp"

#include "trackknife/core/local_sources.hpp"
#include "trackknife/metadata/loudness_sidecar.hpp"

#include <algorithm>
#include <functional>
#include <iterator>
#include <unordered_set>
#include <utility>

namespace trackknife::engine {

namespace {

// The gain an entry plays at, when the decoder's own tags are not it. A
// `.tkmeta` sidecar beside the file comes first -- it is where Melody puts
// gains a file cannot or should not carry, and only the engine can see it.
// Then what the client sent: a CUE sheet's REM lines. A sidecar written for
// another state of the file is stale and ignored.
[[nodiscard]] std::optional<formats::ReplayGainInfo> gain_of(const QueueEntry& entry) {
    const auto& source = entry.source;
    const auto sidecar = metadata::read_loudness_sidecar(source.raw_path);
    if (!sidecar || !*sidecar) {
        return entry.replay_gain;
    }
    const auto revision = core::observe_local_source_revision(source.raw_path);
    if (!revision || !(*sidecar)->matches(*revision)) {
        return entry.replay_gain;
    }
    const auto start = source.segment ? std::optional{source.segment->start_sample} : std::nullopt;
    const auto end = source.segment ? source.segment->end_sample : std::nullopt;
    for (const auto& held : (*sidecar)->entries) {
        if (held.stream_index == source.selection.stream_index &&
            held.subsong_index == source.selection.subsong_index && held.start_sample == start &&
            held.end_sample == end && (held.track_gain_db || held.album_gain_db)) {
            return formats::ReplayGainInfo{.track_gain_db = held.track_gain_db,
                                           .track_peak = held.track_peak,
                                           .album_gain_db = held.album_gain_db,
                                           .album_peak = held.album_peak};
        }
    }
    return entry.replay_gain;
}

// The output when none is chosen: it refuses to play and reports silence, so
// the player never holds a null output and a headless server keeps its queue.
class SilentAudition final : public audio::Audition {
  public:
    [[nodiscard]] audio::LocalAuditionSnapshot snapshot() const override { return {}; }
    [[nodiscard]] core::Result<void>
    load_and_play(audio::TrackSource, std::optional<formats::ReplayGainInfo>) override {
        return refuse();
    }
    [[nodiscard]] core::Result<void>
    restore_paused(audio::TrackSource, core::LocalSourceRevision, std::int64_t,
                   std::optional<formats::ReplayGainInfo>) override {
        return refuse();
    }
    [[nodiscard]] core::Result<void> queue_gapless_next(audio::TrackSource,
                                                        std::optional<formats::ReplayGainInfo>,
                                                        std::uint64_t) override {
        return refuse();
    }
    // Stopping, pausing and settings on nothing are not failures: there is
    // nothing to stop, and a setting applies once there is an output.
    [[nodiscard]] core::Result<void> clear_gapless_next() override { return {}; }
    [[nodiscard]] core::Result<void> play() override { return refuse(); }
    [[nodiscard]] core::Result<void> pause() override { return {}; }
    [[nodiscard]] core::Result<void> stop() override { return {}; }
    [[nodiscard]] core::Result<void> seek_to_seconds(double) override { return {}; }
    [[nodiscard]] core::Result<void> set_volume_percent(int) override { return {}; }
    [[nodiscard]] core::Result<void> set_replay_gain_mode(audio::ReplayGainMode) override {
        return {};
    }
    [[nodiscard]] core::Result<void> set_replay_gain_preamps(audio::ReplayGainPreamps) override {
        return {};
    }
    [[nodiscard]] core::Result<void>
    set_buffer_config(audio::PlaybackBufferDurationConfig) override {
        return {};
    }
    [[nodiscard]] core::Result<void> refresh_output_devices() override { return {}; }
    [[nodiscard]] core::Result<void> set_output_target(std::optional<std::string>) override {
        return {};
    }

  private:
    [[nodiscard]] static core::Result<void> refuse() {
        return core::fail(core::ErrorCode::unsupported, "no output is chosen to play on");
    }
};

[[nodiscard]] bool sounding(const audio::LocalAuditionState state) {
    return state == audio::LocalAuditionState::playing ||
           state == audio::LocalAuditionState::buffering ||
           state == audio::LocalAuditionState::draining;
}

} // namespace

Player::Player(std::unique_ptr<audio::LocalAuditionService> local)
    : local_(std::move(local)), silent_(std::make_unique<SilentAudition>()),
      audition_(local_ ? static_cast<audio::Audition*>(local_.get()) : silent_.get()) {
    static_cast<void>(audition_->set_replay_gain_mode(replay_gain_mode_));
}

std::unique_ptr<Player> Player::create_without_audio() {
    return std::unique_ptr<Player>{new Player{nullptr}};
}

audio::LocalAuditionService* Player::local_output() const noexcept { return local_.get(); }

bool Player::holds(const std::string& raw_path, const audio::Audition* on) const {
    const std::lock_guard guard{mutex_};
    if (on && on != audition_) {
        return false;
    }
    const auto named = [&raw_path](const QueueEntry& entry) {
        return entry.source.raw_path == raw_path;
    };
    return std::ranges::any_of(queue_, named) || std::ranges::any_of(asks_, named);
}

audio::Audition* Player::current_output() const {
    const std::lock_guard guard{mutex_};
    return audition_ == silent_.get() ? nullptr : audition_;
}

core::Result<void> Player::set_output(audio::Audition* output) {
    const std::lock_guard guard{mutex_};
    auto* next = output != nullptr ? output : silent_.get();
    if (next == audition_) {
        return {};
    }
    const auto before = audition_->snapshot();
    const bool was_playing = sounding(before.state);
    std::int64_t position_ms = 0;
    if (before.format && before.format->sample_rate > 0 && !before.raw_path.empty()) {
        position_ms = audio::resume_position_ms(before);
        restored_position_.reset();
    } else if (pending_resume_) {
        // Nothing loaded where it was: whatever was waiting to resume still is.
        position_ms = pending_resume_->position_ms;
    } else if (restored_position_ && restored_position_->entry == anchors_.current) {
        // Still being restored where it was: where the restart left it.
        position_ms = restored_position_->position_ms;
    }
    // One output at a time: the old one falls silent before the new one
    // speaks.
    static_cast<void>(audition_->stop());
    // The gain carries over until Outputs gives the new output its own;
    // the volume is the device's.
    static_cast<void>(next->set_replay_gain_mode(replay_gain_mode_));
    static_cast<void>(next->set_replay_gain_preamps(replay_gain_preamps_));
    audition_ = next;
    gapless_entry_.reset();
    advanced_from_.reset();
    seen_transitions_ = audition_->snapshot().chain_transitions;
    asked_volume_.reset();
    asked_place_.reset();
    if (!loaded_) {
        return {};
    }
    return take_up_locked(position_ms, was_playing,
                          restored_position_ ? restored_position_->revision
                                             : before.source_revision);
}

core::Result<void> Player::resume_output(std::optional<std::int64_t> position_ms,
                                         std::optional<bool> playing) {
    const std::lock_guard guard{mutex_};
    if (!loaded_) {
        return {};
    }
    const auto pending = pending_resume_;
    return take_up_locked(position_ms.value_or(pending ? pending->position_ms : 0),
                          playing.value_or(pending && pending->playing), std::nullopt);
}

bool Player::keep_output(const std::string& raw_path) {
    const std::lock_guard guard{mutex_};
    if (raw_path.empty() || audition_ == silent_.get()) {
        return false;
    }
    const auto* current = anchors_.current.is_nil() ? nullptr : find_locked(anchors_.current);
    const auto* armed = gapless_entry_ ? find_locked(*gapless_entry_) : nullptr;
    const bool held = (current != nullptr && current->source.raw_path == raw_path) ||
                      (armed != nullptr && armed->source.raw_path == raw_path);
    if (held) {
        pending_resume_.reset();
    }
    return held;
}

core::Result<void> Player::take_up_locked(const std::int64_t position_ms, const bool playing,
                                          std::optional<core::LocalSourceRevision> revision) {
    const auto* entry = anchors_.current.is_nil() ? nullptr : find_locked(anchors_.current);
    if (entry == nullptr || audition_ == silent_.get()) {
        pending_resume_.reset();
        return {};
    }
    if (!revision) {
        if (auto observed = core::observe_local_source_revision(entry->source.raw_path)) {
            revision = *observed;
        }
    }
    // Taken up afresh: whatever was armed to follow went with the output's
    // old session, and its count of handovers is where it now stands.
    gapless_entry_.reset();
    advanced_from_.reset();
    loaded_ = true;
    auto restored =
        audition_->restore_paused(entry->source, revision.value_or(core::LocalSourceRevision{}),
                                  position_ms, gain_of(*entry));
    if (!restored) {
        // An output that cannot take it up yet -- an agent not connected --
        // keeps the place, so it resumes there when it can.
        pending_resume_ = PendingResume{.position_ms = position_ms, .playing = playing};
        return std::unexpected(std::move(restored.error()));
    }
    pending_resume_.reset();
    restored_position_.reset();
    seen_transitions_ = audition_->snapshot().chain_transitions;
    if (playing) {
        return audition_->play();
    }
    return {};
}

Player::~Player() = default;

core::Result<std::unique_ptr<Player>> Player::create() {
    auto audition = audio::LocalAuditionService::create();
    if (!audition) {
        return std::unexpected(std::move(audition.error()));
    }
    // Watch the devices from the start, so the first client to ask sees them
    // and a sink appearing later is noticed without being asked.
    static_cast<void>((*audition)->refresh_output_devices());
    return std::unique_ptr<Player>{new Player{std::move(*audition)}};
}

void Player::reset_order_locked() {
    row_ = rows_.find(anchors_.current, row_);
    if (modes_.album_random && !queue_.empty() && reset_album_order_locked()) {
        return;
    }
    if (modes_.random && reset_linked_order_locked()) {
        return;
    }
    order_.reset(static_cast<int>(queue_.size()), row_, modes_.random);
}

std::vector<std::vector<int>> Player::linked_rows_locked() const {
    std::vector<std::vector<int>> groups;
    for (const auto& entries : links_) {
        std::vector<int> rows;
        for (const auto& entry : entries) {
            if (const auto row = rows_.find(entry); row >= 0) {
                rows.push_back(row);
            }
        }
        if (rows.size() > 1U) {
            std::ranges::sort(rows);
            groups.push_back(std::move(rows));
        }
    }
    return groups;
}

bool Player::reset_linked_order_locked() {
    auto groups = linked_rows_locked();
    if (groups.empty()) {
        return false;
    }
    std::vector<bool> grouped(queue_.size(), false);
    for (const auto& rows : groups) {
        for (const auto row : rows) {
            grouped[static_cast<std::size_t>(row)] = true;
        }
    }
    for (std::size_t row = 0; row < queue_.size(); ++row) {
        if (!grouped[row]) {
            groups.push_back({static_cast<int>(row)});
        }
    }
    order_.resetGroups(std::move(groups), row_);
    return true;
}

bool Player::reset_album_order_locked() {
    audio::AlbumGrouper grouper;
    if (!grouper.admits(queue_.size())) {
        modes_.album_random = false;
        return false;
    }
    for (std::size_t index = 0; index < queue_.size(); ++index) {
        if (!grouper.add(queue_[index].group, static_cast<int>(index))) {
            // The budget is exhausted. Turning the mode off rather than
            // playing a truncated album order is the same choice the window
            // makes, and clients see it because modes travel in the state.
            modes_.album_random = false;
            return false;
        }
    }
    order_.resetGroups(grouper.take(), row_);
    return true;
}

audio::RequestQueueState Player::request_state_locked() const {
    return {.active = playing_request_, .pending_empty = requests_.empty()};
}

std::optional<QueueEntry> Player::entry(const core::StableId& entry_id) const {
    const std::lock_guard guard{mutex_};
    const auto* found = find_locked(entry_id);
    return found != nullptr ? std::optional{*found} : std::nullopt;
}

const QueueEntry* Player::find_locked(const core::StableId& entry_id) const {
    if (entry_id.is_nil()) {
        return nullptr;
    }
    if (const auto row = rows_.find(entry_id, row_); row >= 0) {
        return &queue_[static_cast<std::size_t>(row)];
    }
    const auto ask = std::ranges::find(asks_, entry_id, &QueueEntry::entry_id);
    return ask == asks_.end() ? nullptr : &*ask;
}

void Player::prune_asks_locked() {
    std::erase_if(asks_, [this](const QueueEntry& ask) {
        return ask.entry_id != anchors_.current && !std::ranges::contains(requests_, ask.entry_id);
    });
}

std::optional<core::Result<void>> Player::start_next_request_locked() {
    while (!requests_.empty()) {
        const auto wanted = requests_.front();
        requests_.erase(requests_.begin());
        ++requests_revision_;
        ++revision_;
        // A request whose entry has gone is dropped rather than stopping
        // playback: the user asked for something that is no longer there.
        if (const auto* entry = find_locked(wanted); entry != nullptr) {
            return start_locked(*entry, true);
        }
    }
    return std::nullopt;
}

core::Result<void> Player::start_locked(const QueueEntry& entry, const bool from_request) {
    const auto before = audition_->snapshot();
    // Started afresh, from its beginning: where a restart left it is past.
    restored_position_.reset();
    auto started = audition_->load_and_play(entry.source, gain_of(entry));
    if (!started) {
        return std::unexpected(std::move(started.error()));
    }
    loaded_ = true;
    stale_failure_ = before.error ? std::optional{StaleFailure{.instance = before.playback_instance,
                                                               .message = before.error->message}}
                                  : std::nullopt;
    anchor_playback_locked(entry, from_request);
    seen_transitions_ = audition_->snapshot().chain_transitions;
    gapless_entry_.reset();
    refresh_gapless_locked();
    return {};
}

void Player::anchor_playback_locked(const QueueEntry& entry, const bool from_request) {
    if (from_request && !playing_request_) {
        // Record the return point before moving the anchors to the request.
        const auto resume_at = audio::adjacent_playback_row(rows_.resolve(anchors_, row_), modes_,
                                                            order_, request_state_locked(), 1);
        anchors_.request_return =
            resume_at ? queue_[static_cast<std::size_t>(*resume_at)].entry_id : core::StableId{};
    }
    const auto left = anchors_.current;
    anchors_.current = entry.entry_id;
    anchors_.source = entry.source;
    // An ask from outside the list has no row; the list is where the return
    // point leads back to.
    row_ = rows_.find(entry.entry_id);
    playing_request_ = from_request;
    ++revision_;
    // Consume drops the entry playback just left. Done after the new one is
    // anchored, because erasing moves rows and the anchor is what survives
    // that.
    if (modes_.consume_active() && !left.is_nil() && left != anchors_.current) {
        consume_locked(left);
    }
    if (!from_request) {
        // Ordinary playback resumed, so there is nothing to return to.
        anchors_.request_return = core::StableId{};
    }
    if (row_ >= 0) {
        order_.advance(row_, 1);
    }
    if (std::erase(requests_, anchors_.current) != 0) {
        ++requests_revision_;
    }
    prune_asks_locked();
}

void Player::consume_locked(const core::StableId& entry_id) {
    const auto row = rows_.find(entry_id);
    if (row < 0) {
        return;
    }
    queue_.erase(queue_.begin() + row);
    rows_.clear();
    consumed_ = entry_id;
    // A selection played away is no rule's queue.
    if (queue_.empty()) {
        queue_rule_.clear();
    }
    ++revision_;
    if (std::erase(requests_, entry_id) != 0) {
        ++requests_revision_;
    }
    static_cast<void>(modes_.expire_consume());
    reset_order_locked();
}

core::Result<void> Player::unload_locked() {
    loaded_ = false;
    gapless_entry_.reset();
    asked_place_.reset();
    return audition_->stop();
}

void Player::refresh_gapless_locked() {
    // Nothing plays that anything could follow.
    if (!loaded_) {
        return;
    }
    // What plays next if nothing interrupts: a request first, then the order.
    const QueueEntry* next = nullptr;
    bool next_is_request = false;
    // Single stops rather than playing an ask, as advancing does.
    if (!modes_.single_active()) {
        for (const auto& wanted : requests_) {
            if ((next = find_locked(wanted)) != nullptr) {
                next_is_request = true;
                break;
            }
        }
    }
    if (next == nullptr) {
        // Asking the order what is next does not consume it: PlaybackOrder
        // holds its draw in `pending_` and returns the same answer until
        // advance() commits it, precisely so a status refresh can ask
        // repeatedly. A defensive copy here would be waste -- and I wrote one
        // before reading that, then could not make a test fail without it.
        if (const auto choice = audio::automatic_playback_row(rows_.resolve(anchors_, row_), modes_,
                                                              order_, request_state_locked())) {
            next = &queue_[static_cast<std::size_t>(*choice)];
        }
    }
    if (next == nullptr) {
        if (gapless_entry_) {
            static_cast<void>(audition_->clear_gapless_next());
            gapless_entry_.reset();
        }
        return;
    }
    const auto& entry = *next;
    gapless_from_request_ = next_is_request;
    // Checked against what the audition service is actually holding, not
    // against what this class remembers offering. The two disagree whenever
    // something drops the queued continuation -- a seek does -- and trusting
    // the memory means the rest of that track plays with nothing armed, so
    // gapless silently stops working for every track the user seeks in.
    const auto snapshot = audition_->snapshot();
    const bool holding = !snapshot.next_raw_path.empty() &&
                         snapshot.next_raw_path == entry.source.raw_path &&
                         snapshot.next_segment == entry.source.segment;
    if (gapless_entry_ == entry.entry_id && holding) {
        return;
    }
    const auto queued = audition_->queue_gapless_next(entry.source, gain_of(entry), 0U);
    // A rejected continuation is not an error: the formats may differ, and the
    // engine simply plays the next track the ordinary way.
    gapless_entry_ = queued ? std::optional{entry.entry_id} : std::nullopt;
}

void Player::follow_gapless_locked(const audio::LocalAuditionSnapshot& snapshot) {
    if (snapshot.chain_transitions == seen_transitions_) {
        return;
    }
    seen_transitions_ = snapshot.chain_transitions;
    if (!gapless_entry_) {
        return;
    }
    const auto* entry = find_locked(*gapless_entry_);
    gapless_entry_.reset();
    if (entry != nullptr) {
        anchor_playback_locked(*entry, gapless_from_request_);
    }
}

void Player::replace_queue(std::vector<QueueEntry> entries, std::string list, std::string rule,
                           std::string playlist) {
    const std::lock_guard guard{mutex_};
    // Another queue: what played together in the last is nothing to it.
    if (std::ranges::none_of(
            entries, [this](const QueueEntry& entry) { return rows_.find(entry.entry_id) >= 0; })) {
        links_.clear();
    }
    replace_queue_locked(std::move(entries), std::move(list), std::move(rule), std::move(playlist));
}

core::Result<bool>
Player::edit_queue(const std::string& list,
                   const std::function<core::Result<void>(std::vector<QueueEntry>&)>& edit) {
    const std::lock_guard guard{mutex_};
    if (!list.empty() && queue_list_ != list) {
        return false;
    }
    auto queue = queue_;
    if (auto edited = edit(queue); !edited) {
        return std::unexpected(std::move(edited.error()));
    }
    // An edited selection is not the rule's any more.
    replace_queue_locked(std::move(queue), queue_list_, {}, queue_playlist_);
    return true;
}

bool Player::follow_list(const std::string& list, std::vector<QueueEntry> entries,
                         const std::vector<core::StableId>& fresh) {
    const std::lock_guard guard{mutex_};
    if (list.empty() || queue_list_ != list) {
        return false;
    }
    const std::unordered_set<core::StableId> added(fresh.begin(), fresh.end());
    std::erase_if(entries, [&](const QueueEntry& entry) {
        return !added.contains(entry.entry_id) && rows_.find(entry.entry_id) < 0;
    });
    replace_queue_locked(std::move(entries), list, {});
    return true;
}

void Player::replace_queue_locked(std::vector<QueueEntry> entries, std::string list,
                                  std::string rule, std::string playlist) {
    queue_ = std::move(entries);
    rows_.clear();
    queue_list_ = std::move(list);
    queue_rule_ = std::move(rule);
    queue_playlist_ = std::move(playlist);
    ++revision_;
    // The playing entry is followed by identity. If it has gone,
    // playback is not silently handed to whatever now sits at its old row.
    if (std::erase_if(requests_, [this](const core::StableId& wanted) {
            return find_locked(wanted) == nullptr;
        }) != 0) {
        ++requests_revision_;
    }
    row_ = rows_.find(anchors_.current);
    // An ask that is playing has no row and is still playing. Anything else
    // that plays and has gone -- the queue cleared, its row removed -- stops:
    // playing, or paused on, what no queue holds any more would leave a
    // track that toggle resumes and nothing shows.
    if (row_ < 0 && !anchors_.current.is_nil() &&
        !std::ranges::contains(asks_, anchors_.current, &QueueEntry::entry_id)) {
        static_cast<void>(unload_locked());
        anchors_.current = core::StableId{};
        anchors_.source = {};
    }
    reset_order_locked();
    refresh_gapless_locked();
}

std::string Player::queue_list() const {
    const std::lock_guard guard{mutex_};
    return queue_list_;
}

std::string Player::queue_playlist() const {
    const std::lock_guard guard{mutex_};
    return queue_playlist_;
}

void Player::forget_queue_list(const std::string& list) {
    const std::lock_guard guard{mutex_};
    for (auto* held : {&queue_list_, &queue_playlist_}) {
        if (!list.empty() && *held == list) {
            held->clear();
            ++revision_;
        }
    }
}

std::string Player::queue_rule() const {
    const std::lock_guard guard{mutex_};
    return queue_rule_;
}

bool Player::forget_queue_rule(const std::string& rule) {
    const std::lock_guard guard{mutex_};
    if (rule.empty() || queue_rule_ != rule) {
        return false;
    }
    queue_rule_.clear();
    ++revision_;
    return true;
}

bool Player::ends_after_current() const {
    const std::lock_guard guard{mutex_};
    if (anchors_.current.is_nil() || !requests_.empty() || modes_.single_active()) {
        return false;
    }
    // Asked of a copy of the order: asking can draw the next random row, and
    // looking must not change what plays next.
    auto order = order_;
    return !audio::automatic_playback_row(rows_.resolve(anchors_, row_), modes_, order,
                                          request_state_locked());
}

void Player::append_to_queue(std::vector<QueueEntry> entries) {
    if (entries.empty()) {
        return;
    }
    const std::lock_guard guard{mutex_};
    queue_.insert(queue_.end(), std::make_move_iterator(entries.begin()),
                  std::make_move_iterator(entries.end()));
    ++revision_;
    // The entry playing keeps its row. The order is made again over the
    // longer queue -- as replacing it does -- so the new rows are in it:
    // in sequence they follow, in random they join a new cycle.
    reset_order_locked();
    refresh_gapless_locked();
}

void Player::relocate(const std::string& from_raw_path, const std::string& to_raw_path) {
    const std::lock_guard guard{mutex_};
    auto moved = false;
    const auto follow = [&](audio::TrackSource& source) {
        if (source.raw_path == from_raw_path) {
            source.raw_path = to_raw_path;
            moved = true;
        }
    };
    for (auto& entry : queue_) {
        follow(entry.source);
    }
    for (auto& entry : asks_) {
        follow(entry.source);
    }
    follow(anchors_.source);
    if (!moved) {
        return;
    }
    ++revision_;
    // A continuation armed with the old path would not open: offered again.
    refresh_gapless_locked();
}

std::vector<QueueEntry> Player::queue() const {
    const std::lock_guard guard{mutex_};
    return queue_;
}

core::Result<void> Player::request(const core::StableId& entry_id) {
    const std::lock_guard guard{mutex_};
    if (find_locked(entry_id) == nullptr) {
        return core::fail(core::ErrorCode::not_found, "no such entry in the queue",
                          {{.key = "entry", .value = entry_id.to_string()}});
    }
    requests_.push_back(entry_id);
    ++requests_revision_;
    ++revision_;
    return {};
}

std::vector<core::StableId> Player::requests() const {
    const std::lock_guard guard{mutex_};
    return requests_;
}

std::vector<QueueEntry> Player::request_entries() const {
    const std::lock_guard guard{mutex_};
    std::vector<QueueEntry> entries;
    for (const auto& wanted : requests_) {
        if (const auto* entry = find_locked(wanted); entry != nullptr) {
            entries.push_back(*entry);
        }
    }
    return entries;
}

core::Result<void> Player::set_requests(const std::vector<core::StableId>& entries) {
    const std::lock_guard guard{mutex_};
    for (const auto& wanted : entries) {
        if (find_locked(wanted) == nullptr) {
            return core::fail(core::ErrorCode::not_found, "no such entry in the queue",
                              {{.key = "entry", .value = wanted.to_string()}});
        }
    }
    requests_ = entries;
    ++requests_revision_;
    ++revision_;
    prune_asks_locked();
    refresh_gapless_locked();
    return {};
}

void Player::enqueue(std::vector<QueueEntry> entries) {
    const std::lock_guard guard{mutex_};
    for (auto& entry : entries) {
        if (find_locked(entry.entry_id) != nullptr) {
            continue;
        }
        asks_.push_back(std::move(entry));
    }
    // Held but not yet requested: set_requests, which follows, names them.
    // The list, its order and its revision are untouched.
}

void Player::clear_requests() {
    const std::lock_guard guard{mutex_};
    requests_.clear();
    ++requests_revision_;
    ++revision_;
    prune_asks_locked();
    refresh_gapless_locked();
}

core::Result<void> Player::link_entries(const std::vector<core::StableId>& entries) {
    const std::lock_guard guard{mutex_};
    std::unordered_set<core::StableId> chosen(entries.begin(), entries.end());
    std::erase_if(chosen, [this](const auto& entry) { return rows_.find(entry) < 0; });
    if (chosen.size() < 2U) {
        return core::fail(core::ErrorCode::not_found, "fewer than two of them are in the queue");
    }
    std::vector<core::StableId> group(chosen.begin(), chosen.end());
    const auto is_chosen = [&chosen](const auto& entry) { return chosen.contains(entry); };
    std::erase_if(links_, [&](const auto& held) {
        if (std::ranges::none_of(held, is_chosen)) {
            return false;
        }
        std::ranges::copy_if(held, std::back_inserter(group), std::not_fn(is_chosen));
        return true;
    });
    links_.push_back(std::move(group));
    links_changed_locked();
    return {};
}

void Player::unlink_entries(const std::vector<core::StableId>& entries) {
    const std::lock_guard guard{mutex_};
    const std::unordered_set<core::StableId> chosen(entries.begin(), entries.end());
    std::erase_if(links_, [&chosen](auto& held) {
        std::erase_if(held, [&chosen](const auto& entry) { return chosen.contains(entry); });
        return held.size() < 2U;
    });
    links_changed_locked();
}

void Player::links_changed_locked() {
    ++revision_;
    reset_order_locked();
    refresh_gapless_locked();
}

std::vector<std::vector<core::StableId>> Player::links() const {
    const std::lock_guard guard{mutex_};
    std::vector<std::vector<core::StableId>> groups;
    for (const auto& rows : linked_rows_locked()) {
        auto& group = groups.emplace_back();
        for (const auto row : rows) {
            group.push_back(queue_[static_cast<std::size_t>(row)].entry_id);
        }
    }
    return groups;
}

core::Result<void> Player::play_entry(const core::StableId& entry_id) {
    const std::lock_guard guard{mutex_};
    const auto row = rows_.find(entry_id, row_);
    if (row < 0) {
        return core::fail(core::ErrorCode::not_found, "no such entry in the queue",
                          {{.key = "entry", .value = entry_id.to_string()}});
    }
    return start_locked(queue_[static_cast<std::size_t>(row)]);
}

core::Result<void> Player::set_volume_percent(const int percent) {
    std::function<void()> observer;
    core::Result<void> set;
    {
        const std::lock_guard guard{mutex_};
        set = audition_->set_volume_percent(percent);
        if (set) {
            asked_volume_ = AskedVolume{
                .output = audition_, .percent = percent, .at = std::chrono::steady_clock::now()};
            observer = output_settings_observer_;
        }
    }
    if (observer) {
        observer();
    }
    return set;
}

void Player::on_output_settings(std::function<void()> observer) {
    const std::lock_guard guard{mutex_};
    output_settings_observer_ = std::move(observer);
}

void Player::set_speakers_taken_by(std::string engine) {
    const std::lock_guard guard{mutex_};
    speakers_taken_by_ = std::move(engine);
}

core::Result<void> Player::set_replay_gain_mode(const audio::ReplayGainMode mode) {
    std::function<void()> observer;
    core::Result<void> set;
    {
        const std::lock_guard guard{mutex_};
        if (mode != replay_gain_mode_) {
            replay_gain_mode_ = mode;
            ++revision_;
        }
        set = audition_->set_replay_gain_mode(mode);
        observer = output_settings_observer_;
    }
    if (observer) {
        observer();
    }
    return set;
}

core::Result<void> Player::set_replay_gain_preamps(const audio::ReplayGainPreamps preamps) {
    const std::lock_guard guard{mutex_};
    if (preamps != replay_gain_preamps_) {
        replay_gain_preamps_ = preamps;
        ++revision_;
    }
    return audition_->set_replay_gain_preamps(preamps);
}

core::Result<void> Player::set_output_target(std::optional<std::string> target) {
    const std::lock_guard guard{mutex_};
    return audition_->set_output_target(std::move(target));
}

core::Result<void> Player::refresh_output_devices() {
    const std::lock_guard guard{mutex_};
    return audition_->refresh_output_devices();
}

core::Result<void> Player::set_buffer_config(const audio::PlaybackBufferDurationConfig buffer) {
    const std::lock_guard guard{mutex_};
    return audition_->set_buffer_config(buffer);
}

std::optional<Player::Output> Player::local_settings() const {
    if (!local_) {
        return std::nullopt;
    }
    const auto snapshot = local_->snapshot();
    return Output{.target = snapshot.output_target, .buffer = snapshot.configured_buffer};
}

void Player::restore_local_settings(const Output& settings) {
    if (!local_) {
        return;
    }
    static_cast<void>(local_->set_output_target(settings.target));
    // A value this engine would refuse is left at its default.
    if (audio::valid_local_audition_buffer_config(settings.buffer)) {
        static_cast<void>(local_->set_buffer_config(settings.buffer));
    }
}

core::Result<void> Player::resume() {
    const std::lock_guard guard{mutex_};
    if (!loaded_) {
        // Played to its end: that track again, from its beginning. Stopped, or
        // that one consumed: the queue from its first entry, as a player's Play
        // does.
        if (const auto* entry = find_locked(anchors_.current)) {
            return start_locked(*entry, playing_request_);
        }
        if (queue_.empty()) {
            return core::fail(core::ErrorCode::not_found, "nothing to play");
        }
        return start_locked(queue_.front());
    }
    const auto snapshot = audition_->snapshot();
    if (snapshot.state == audio::LocalAuditionState::failed) {
        follow_gapless_locked(snapshot);
        const auto* entry = find_locked(anchors_.current);
        if (entry && snapshot.raw_path == entry->source.raw_path && snapshot.format &&
            snapshot.format->sample_rate > 0) {
            return take_up_locked(audio::resume_position_ms(snapshot), true,
                                  snapshot.source_revision);
        }
    }
    return audition_->play();
}

core::Result<void> Player::pause() {
    const std::lock_guard guard{mutex_};
    return audition_->pause();
}

core::Result<void> Player::stop() {
    const std::lock_guard guard{mutex_};
    auto stopped = unload_locked();
    if (!anchors_.current.is_nil()) {
        ++revision_;
    }
    restored_position_.reset();
    anchors_.current = core::StableId{};
    anchors_.source = {};
    row_ = -1;
    return stopped;
}

core::Result<void> Player::seek_ms(const std::int64_t position_ms) {
    const std::lock_guard guard{mutex_};
    if (position_ms < 0) {
        return core::fail(core::ErrorCode::invalid_argument, "a position cannot be negative");
    }
    if (!loaded_) {
        return {};
    }
    auto sought = audition_->seek_to_seconds(static_cast<double>(position_ms) / 1000.0);
    if (sought) {
        // Asked while the restart's place is still being opened: an output
        // chosen now takes it up where it was sent, not where it was left.
        if (restored_position_) {
            restored_position_->position_ms = position_ms;
        }
        asked_place_ = AskedPlace{.output = audition_,
                                  .instance = audition_->snapshot().playback_instance,
                                  .position_ms = position_ms,
                                  .at = std::chrono::steady_clock::now()};
    }
    return sought;
}

core::Result<void> Player::step(const int direction) {
    const std::lock_guard guard{mutex_};
    // A request is an explicit ask and outranks the order, but only going
    // forward: stepping back means "the track before this one", not "undo a
    // request nobody has heard yet".
    if (direction > 0) {
        if (auto started = start_next_request_locked()) {
            return std::move(*started);
        }
    }
    const auto choice = audio::adjacent_playback_row(rows_.resolve(anchors_, row_), modes_, order_,
                                                     request_state_locked(), direction);
    if (!choice) {
        return core::fail(core::ErrorCode::not_found, "nothing to play in that direction");
    }
    return start_locked(queue_[static_cast<std::size_t>(*choice)]);
}

audio::PlaybackModes Player::modes() const {
    const std::lock_guard guard{mutex_};
    return modes_;
}

void Player::set_modes(audio::PlaybackModes modes) {
    const std::lock_guard guard{mutex_};
    modes_ = modes;
    ++revision_;
    // Random and album-random change the traversal, so the order is rebuilt
    // rather than left describing the previous mode -- and with it whatever
    // was queued to follow, which was chosen under the old one.
    reset_order_locked();
    refresh_gapless_locked();
}

bool Player::armed_continuation() const {
    const std::lock_guard guard{mutex_};
    return !audition_->snapshot().next_raw_path.empty();
}

bool Player::advance_if_ended() {
    const std::lock_guard guard{mutex_};
    const auto snapshot = audition_->snapshot();
    // A gapless takeover is already the next track playing, so the anchors
    // follow it before anything decides the output is idle.
    follow_gapless_locked(snapshot);
    if (snapshot.state != audio::LocalAuditionState::ended) {
        advanced_from_.reset();
        refresh_gapless_locked();
        return false;
    }
    // "Ended" persists until the next load, so without this the same finished
    // track would dispatch an advance on every tick and race through the
    // queue. Remembering which entry was advanced from is what makes it once.
    if (advanced_from_ == anchors_.current) {
        return false;
    }
    advanced_from_ = anchors_.current;

    // An explicit ask outranks the order, exactly as it does when the user
    // presses next -- unless single is active, where the point is to stop.
    if (!modes_.single_active()) {
        if (auto started = start_next_request_locked()) {
            return started->has_value();
        }
    }
    // The request state is the real one: a request that ends by itself
    // returns to where the list was, exactly as pressing next does. Passing
    // "no request" here once meant an ask from outside the list ended in
    // silence.
    const auto choice = audio::automatic_playback_row(rows_.resolve(anchors_, row_), modes_, order_,
                                                      request_state_locked());
    if (!choice) {
        // Nothing follows: the queue is done, or single mode says stop here.
        // The anchors stay where they are so a client can still see what was
        // playing, which is what the window shows after a list finishes --
        // unless consume removes the entry, since a finished track is
        // consumed whether or not anything plays after it.
        if (modes_.consume_active()) {
            consume_locked(anchors_.current);
        }
        if (modes_.expire_single()) {
            reset_order_locked();
        }
        // The output lets go of the file, which could not be removed while it
        // is open.
        static_cast<void>(unload_locked());
        return false;
    }
    const auto started = start_locked(queue_[static_cast<std::size_t>(*choice)]);
    if (modes_.expire_single()) {
        reset_order_locked();
    }
    return started.has_value();
}

Player::Observations Player::observe(const std::int64_t monotonic_ms) {
    const std::lock_guard guard{mutex_};
    const auto snapshot = audition_->snapshot();
    Observations observations;
    follow_gapless_locked(snapshot);
    refresh_gapless_locked();

    // A moment counts only while the
    // output is actually carrying audio, and only against a playback instance
    // that distinguishes replaying a file from continuing it.
    const auto observation = audio::listen_observation(snapshot);
    if (listening_.observe(observation.identity, observation.duration_seconds,
                           observation.position_seconds, observation.playing, monotonic_ms) &&
        !anchors_.current.is_nil()) {
        observations.listened_entry = anchors_.current;
        observations.listened_source = anchors_.source;
    }

    if (audio::resumable(snapshot) && !anchors_.current.is_nil()) {
        observations.resume_entry = anchors_.current;
        observations.resume_source = anchors_.source;
        observations.resume_position_ms = audio::resume_position_ms(snapshot);
    }
    return observations;
}

Player::Checkpoint Player::checkpoint(const std::optional<std::uint64_t> written) const {
    const std::lock_guard guard{mutex_};
    const auto snapshot = audition_->snapshot();
    Position position{.entry = anchors_.current,
                      .position_ms = audio::resume_position_ms(snapshot),
                      .revision = snapshot.source_revision};
    // An output may still be opening the file, or may not have connected
    // yet. A save in the meantime must not erase the place we just read.
    if (restored_position_ && restored_position_->entry == position.entry &&
        (snapshot.raw_path.empty() || snapshot.state == audio::LocalAuditionState::loading)) {
        position = *restored_position_;
    }
    Checkpoint result{.revision = revision_, .position = position, .contents = std::nullopt};
    if (written != revision_) {
        result.contents = SavedQueue{.queue = queue_,
                                     .queue_list = queue_list_,
                                     .queue_playlist = queue_playlist_,
                                     .queue_rule = queue_rule_,
                                     .asks = asks_,
                                     .request_return = anchors_.request_return,
                                     .playing_request = playing_request_,
                                     .requests = requests_,
                                     .links = links_,
                                     .modes = modes_,
                                     .replay_gain_mode = replay_gain_mode_,
                                     .replay_gain_preamps = replay_gain_preamps_};
    }
    return result;
}

bool Player::restore(SavedQueue state, const Position& position) {
    const std::lock_guard guard{mutex_};
    queue_ = std::move(state.queue);
    rows_.clear();
    queue_list_ = std::move(state.queue_list);
    queue_playlist_ = std::move(state.queue_playlist);
    queue_rule_ = std::move(state.queue_rule);
    asks_ = std::move(state.asks);
    modes_ = state.modes;
    replay_gain_mode_ = state.replay_gain_mode;
    replay_gain_preamps_ = state.replay_gain_preamps;
    static_cast<void>(audition_->set_replay_gain_mode(replay_gain_mode_));
    static_cast<void>(audition_->set_replay_gain_preamps(replay_gain_preamps_));
    requests_ = std::move(state.requests);
    links_ = std::move(state.links);
    ++requests_revision_;
    anchors_.request_return = state.request_return;
    playing_request_ = state.playing_request;
    anchors_.current = position.entry;
    consumed_ = core::StableId{};
    ++revision_;

    row_ = rows_.find(anchors_.current);
    const auto* anchored = find_locked(anchors_.current);
    if (anchored == nullptr) {
        // The entry is gone from the queue it was in. The queue still comes
        // back; nothing is anchored in it.
        anchors_.current = core::StableId{};
        anchors_.source = {};
        prune_asks_locked();
        reset_order_locked();
        return false;
    }
    const auto entry = *anchored;
    anchors_.source = entry.source;
    reset_order_locked();
    if (!position.revision) {
        // Nothing was playing when this was written, or the source had no
        // revision to check. The queue is restored and nothing is loaded.
        return false;
    }
    restored_position_ = position;
    loaded_ = true;
    // Paused rather than playing: coming back from a restart and starting to
    // make noise unasked is not a restore, it is a surprise.
    auto restored = audition_->restore_paused(entry.source, *position.revision,
                                              position.position_ms, gain_of(entry));
    if (!restored) {
        // No output yet, or one that cannot take it: the place waits for the
        // output that can, as resume_output() and set_output() expect.
        pending_resume_ = PendingResume{.position_ms = position.position_ms, .playing = false};
        return false;
    }
    seen_transitions_ = audition_->snapshot().chain_transitions;
    refresh_gapless_locked();
    return true;
}

std::uint64_t Player::revision() const {
    const std::lock_guard guard{mutex_};
    return revision_;
}

Player::State Player::state() const {
    const std::lock_guard guard{mutex_};
    const auto snapshot = audition_->snapshot();
    State current;
    current.sequence = ++state_sequence_;
    switch (snapshot.state) {
    case audio::LocalAuditionState::playing:
    case audio::LocalAuditionState::draining:
        current.status = "playing";
        break;
    case audio::LocalAuditionState::paused:
        current.status = "paused";
        break;
    case audio::LocalAuditionState::loading:
    case audio::LocalAuditionState::buffering:
        current.status = "loading";
        break;
    default:
        current.status = "stopped";
        break;
    }
    current.entry = anchors_.current;
    current.source = anchors_.source;
    current.position_ms = audio::resume_position_ms(snapshot);
    if (const auto* playing = find_locked(anchors_.current); playing != nullptr) {
        current.duration_ms = playing->duration_ms.value_or(-1);
    }
    current.queue_size = queue_.size();
    current.queue_list = queue_list_;
    current.queue_playlist = queue_playlist_;
    current.queue_rule = queue_rule_;
    current.requests = requests_.size();
    current.requests_revision = requests_revision_;
    current.modes = modes_;
    current.volume_percent = snapshot.volume_percent;
    // Told but not yet shown by the output: what it was told.
    constexpr auto patience = std::chrono::seconds{2};
    const auto now = std::chrono::steady_clock::now();
    if (asked_volume_) {
        if (asked_volume_->output != audition_ || now - asked_volume_->at > patience ||
            snapshot.volume_percent == asked_volume_->percent) {
            asked_volume_.reset();
        } else {
            current.volume_percent = asked_volume_->percent;
        }
    }
    if (asked_place_) {
        // Arrived: at the place, or played on from it since -- never more
        // than the time gone by, and a little for the output's own clock.
        const auto since =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - asked_place_->at).count();
        const bool arrived = current.position_ms >= asked_place_->position_ms - 250 &&
                             current.position_ms <= asked_place_->position_ms + since + 500;
        if (asked_place_->output != audition_ ||
            asked_place_->instance != snapshot.playback_instance ||
            now - asked_place_->at > patience || arrived) {
            asked_place_.reset();
        } else {
            current.position_ms = asked_place_->position_ms;
        }
    }
    current.gapless_entry = gapless_entry_.value_or(core::StableId{});
    current.instance = snapshot.playback_instance;
    current.consumed = consumed_;
    current.queue_revision = revision_;
    current.replay_gain_mode = replay_gain_mode_;
    current.replay_gain_preamps = replay_gain_preamps_;
    current.output_target = snapshot.output_target;
    current.default_output = snapshot.default_output_target;
    current.output_available = snapshot.output_target_available;
    current.devices = snapshot.devices;
    current.output_suspended = snapshot.output_suspended;
    current.speakers_taken_by = speakers_taken_by_;
    current.buffer = snapshot.configured_buffer;
    current.buffer_pending =
        snapshot.active_buffer && *snapshot.active_buffer != snapshot.configured_buffer;
    current.underruns = snapshot.underrun_count;
    if (snapshot.error &&
        !(stale_failure_ && stale_failure_->instance == snapshot.playback_instance &&
          stale_failure_->message == snapshot.error->message)) {
        current.error = snapshot.error->message;
    }
    return current;
}

} // namespace trackknife::engine
