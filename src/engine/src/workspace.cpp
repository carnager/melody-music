// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/workspace.hpp"

namespace trackknife::engine {

core::Result<Workspace> Workspace::open(const std::filesystem::path& database) {
    auto repository = persistence::ListRepository::open(database);
    if (!repository) {
        return std::unexpected(std::move(repository.error()));
    }
    return Workspace{std::move(*repository)};
}

core::Result<persistence::LocalSourceRelocationResult>
Workspace::relocate_local_source(const persistence::LocalSourceRelocation& relocation) {
    const std::lock_guard guard{*mutex_};
    return repository_.relocate_local_source(relocation);
}

core::Result<std::vector<persistence::SavedDestinationProfile>>
Workspace::load_destination_profiles() const {
    const std::lock_guard guard{*mutex_};
    return repository_.load_destination_profiles();
}

core::Result<void>
Workspace::upsert_destination_profile(const persistence::SavedDestinationProfile& saved_profile) {
    const std::lock_guard guard{*mutex_};
    return repository_.upsert_destination_profile(saved_profile);
}

core::Result<void> Workspace::remove_destination_profile(const core::StableId& id) {
    const std::lock_guard guard{*mutex_};
    return repository_.remove_destination_profile(id);
}

core::Result<std::optional<persistence::LocalListeningHistory>>
Workspace::lookup_local_listening_history(const persistence::ListItem& source) const {
    const std::lock_guard guard{*mutex_};
    return repository_.lookup_local_listening_history(source);
}

core::Result<std::string> Workspace::local_listening_key(const persistence::ListItem& source) {
    const std::lock_guard guard{*mutex_};
    return repository_.local_listening_key(source);
}

core::Result<void> Workspace::record_local_listen(const persistence::ListItem& source,
                                                  core::StableId occurrence_id,
                                                  std::int64_t played_at_ms) {
    const std::lock_guard guard{*mutex_};
    return repository_.record_local_listen(source, occurrence_id, played_at_ms);
}

core::Result<void> Workspace::save_local_resume(const std::string_view track_hash,
                                                const std::int64_t position_ms,
                                                const std::int64_t updated_at_ms) {
    const std::lock_guard guard{*mutex_};
    return repository_.save_local_resume(track_hash, position_ms, updated_at_ms);
}

core::Result<void> Workspace::save_engine_state(const std::string_view key,
                                                const std::string_view value,
                                                const std::int64_t updated_at_ms) {
    const std::lock_guard guard{*mutex_};
    return repository_.save_engine_state(key, value, updated_at_ms);
}

core::Result<std::optional<std::string>>
Workspace::load_engine_state(const std::string_view key) const {
    const std::lock_guard guard{*mutex_};
    return repository_.load_engine_state(key);
}

core::Result<std::vector<persistence::EngineListSummary>> Workspace::load_engine_lists() const {
    const std::lock_guard guard{*mutex_};
    return repository_.load_engine_lists();
}

core::Result<std::optional<persistence::EngineList>>
Workspace::load_engine_list(const core::StableId& id) const {
    const std::lock_guard guard{*mutex_};
    return repository_.load_engine_list(id);
}

core::Result<persistence::EngineListSummary> Workspace::save_engine_list(
    const core::StableId& id, const std::string_view name, const persistence::EngineListKind kind,
    const std::vector<persistence::EngineListItem>& items,
    const std::optional<std::uint64_t> expected_revision, const std::int64_t now_ms) {
    const std::lock_guard guard{*mutex_};
    return repository_.save_engine_list(id, name, kind, items, expected_revision, now_ms);
}

core::Result<persistence::EngineList>
Workspace::edit_engine_list(const core::StableId& id, const std::uint64_t expected_revision,
                            const std::vector<persistence::ListEdit>& edits,
                            const std::int64_t now_ms, const std::optional<std::string_view> name,
                            const std::optional<persistence::EngineListKind> kind,
                            const bool with_items) {
    const std::lock_guard guard{*mutex_};
    return repository_.edit_engine_list(id, expected_revision, edits, now_ms, name, kind,
                                        with_items);
}

core::Result<persistence::EngineListSummary>
Workspace::rename_engine_list(const core::StableId& id, const std::string_view name,
                              const std::optional<std::uint64_t> expected_revision,
                              const std::int64_t now_ms) {
    const std::lock_guard guard{*mutex_};
    return repository_.rename_engine_list(id, name, expected_revision, now_ms);
}

core::Result<bool>
Workspace::delete_engine_list(const core::StableId& id,
                              const std::optional<std::uint64_t> expected_revision) {
    const std::lock_guard guard{*mutex_};
    return repository_.delete_engine_list(id, expected_revision);
}

core::Result<std::pair<std::uint64_t, std::vector<std::optional<std::string>>>>
Workspace::engine_list_entry_paths(const core::StableId& id,
                                   const std::vector<core::StableId>& entries) const {
    const std::lock_guard guard{*mutex_};
    return repository_.engine_list_entry_paths(id, entries);
}

core::Result<std::vector<std::optional<std::pair<std::string, core::LocalSourceRevision>>>>
Workspace::resolve_local_source_moves(
    const std::vector<std::pair<std::string, core::LocalSourceRevision>>& sources) const {
    const std::lock_guard guard{*mutex_};
    return repository_.resolve_local_source_moves(sources);
}

core::Result<persistence::EngineListSummary>
Workspace::draft_engine_list(const core::StableId& of, const core::StableId& id,
                             const std::int64_t now_ms) {
    const std::lock_guard guard{*mutex_};
    return repository_.draft_engine_list(of, id, now_ms);
}

core::Result<persistence::EngineListSummary>
Workspace::commit_engine_list_draft(const core::StableId& id, const bool force,
                                    const std::int64_t now_ms) {
    const std::lock_guard guard{*mutex_};
    return repository_.commit_engine_list_draft(id, force, now_ms);
}

core::Result<std::vector<persistence::EngineListSummary>>
Workspace::relocate_engine_list_paths(const std::vector<std::pair<std::string, std::string>>& moves,
                                      const std::int64_t now_ms) {
    const std::lock_guard guard{*mutex_};
    return repository_.relocate_engine_list_paths(moves, now_ms);
}

core::Result<std::vector<persistence::EngineListSummary>>
Workspace::drop_engine_list_paths(const std::vector<std::string>& raw_paths,
                                  const core::StableId& playing, const std::int64_t now_ms) {
    const std::lock_guard guard{*mutex_};
    return repository_.drop_engine_list_paths(raw_paths, playing, now_ms);
}

} // namespace trackknife::engine
