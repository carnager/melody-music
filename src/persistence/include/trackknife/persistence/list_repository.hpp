// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/local_sources.hpp"
#include "trackknife/core/result.hpp"
#include "trackknife/core/stable_id.hpp"
#include "trackknife/metadata/document.hpp"
#include "trackknife/persistence/list_types.hpp"
#include "trackknife/persistence/saved_presets.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace trackknife::persistence {

struct StateDatabase;

struct LocalSourceRelocation {
    core::StableId operation_id;
    std::string source_reference;
    std::string target_reference;
    core::LocalSourceRevision previous_revision;
    core::LocalSourceRevision published_revision;
    // Present only when publication changed embedded content: the library
    // row is then described from it rather than copied from the source's.
    std::optional<metadata::MetadataDocument> published_document;
};

struct LocalSourceRelocationResult {
    bool already_applied{false};

    friend bool operator==(const LocalSourceRelocationResult&,
                           const LocalSourceRelocationResult&) = default;
};

class ListRepository final {
  public:
    ListRepository(ListRepository&&) noexcept;
    ListRepository& operator=(ListRepository&&) noexcept;
    ListRepository(const ListRepository&) = delete;
    ListRepository& operator=(const ListRepository&) = delete;
    ~ListRepository();

    [[nodiscard]] static core::Result<ListRepository> open(const std::filesystem::path& path);

    [[nodiscard]] core::Result<unsigned> schema_version() const;
    // Records a file's move -- for resolve_local_source_moves -- and moves
    // its library row and listening history with it, in one transaction.
    // The operation identity makes recovery's replay a no-op.
    [[nodiscard]] core::Result<LocalSourceRelocationResult>
    relocate_local_source(const LocalSourceRelocation& relocation);
    [[nodiscard]] core::Result<std::vector<SavedMetadataTransformationChain>>
    load_metadata_transformation_chains() const;
    [[nodiscard]] core::Result<void>
    upsert_metadata_transformation_chain(const SavedMetadataTransformationChain& saved_chain);
    [[nodiscard]] core::Result<void> remove_metadata_transformation_chain(const core::StableId& id);
    [[nodiscard]] core::Result<std::vector<SavedOutputLayoutProfile>>
    load_output_layout_profiles() const;
    [[nodiscard]] core::Result<void>
    upsert_output_layout_profile(const SavedOutputLayoutProfile& saved_profile);
    [[nodiscard]] core::Result<void> remove_output_layout_profile(const core::StableId& id);
    [[nodiscard]] core::Result<std::vector<SavedDestinationProfile>>
    load_destination_profiles() const;
    [[nodiscard]] core::Result<void>
    upsert_destination_profile(const SavedDestinationProfile& saved_profile);
    [[nodiscard]] core::Result<void> remove_destination_profile(const core::StableId& id);

    [[nodiscard]] core::Result<std::vector<SavedEncoderPreset>> load_encoder_presets() const;
    [[nodiscard]] core::Result<void> upsert_encoder_preset(const SavedEncoderPreset& saved_preset);
    [[nodiscard]] core::Result<void> remove_encoder_preset(const core::StableId& id);

    [[nodiscard]] core::Result<std::vector<SavedSearch>> load_saved_searches() const;
    [[nodiscard]] core::Result<void> save_search(const SavedSearch& search);
    [[nodiscard]] core::Result<void> remove_search(const SavedSearch& expected);

    [[nodiscard]] core::Result<std::optional<LocalListeningHistory>>
    load_local_listening_history(std::string_view track_hash) const;
    // Read-only lookup: an unseen qualified source has no history; never creates identity rows.
    [[nodiscard]] core::Result<std::optional<LocalListeningHistory>>
    lookup_local_listening_history(const ListItem& source) const;
    // Resolves a revision-qualified local source; may create its durable identity.
    [[nodiscard]] core::Result<std::string> local_listening_key(const ListItem& source);
    // Atomically deduplicates a qualified playback occurrence and increments history.
    [[nodiscard]] core::Result<void> record_local_listen(const ListItem& source,
                                                         core::StableId occurrence_id,
                                                         std::int64_t played_at_ms);
    // Each call records one distinct qualified listen. Callers must serialize
    // delivery and must not retry a write with an ambiguous outcome.
    [[nodiscard]] core::Result<void> record_local_play(std::string_view track_hash,
                                                       std::int64_t played_at_ms);
    [[nodiscard]] core::Result<void> save_local_resume(std::string_view track_hash,
                                                       std::int64_t position_ms,
                                                       std::int64_t updated_at_ms);

    // Whatever the engine needs to remember between runs, stored as
    // its own document under a versioned key. Deliberately opaque here -- the
    // repository is not the place that knows what a queue is.
    [[nodiscard]] core::Result<void> save_engine_state(std::string_view key, std::string_view value,
                                                       std::int64_t updated_at_ms);
    // Absent is an empty optional, not an error: an engine that has never run
    // has nothing to restore, and that is ordinary.
    [[nodiscard]] core::Result<std::optional<std::string>>
    load_engine_state(std::string_view key) const;

    // Lists, the engine's own -- working and saved -- not list_documents,
    // which is Trackknife's workspace and rewritten whole by it.
    [[nodiscard]] core::Result<std::vector<EngineListSummary>> load_engine_lists() const;
    // Where each file now is, by the move journal -- a file moved
    // by this engine since a client saw it at that path and revision; empty
    // for one not moved. What a tab kept in a client follows a move by.
    [[nodiscard]] core::Result<
        std::vector<std::optional<std::pair<std::string, core::LocalSourceRevision>>>>
    resolve_local_source_moves(
        const std::vector<std::pair<std::string, core::LocalSourceRevision>>& sources) const;
    // Empty when there is no such list.
    [[nodiscard]] core::Result<std::optional<EngineList>>
    load_engine_list(const core::StableId& id) const;
    // Creates it, or replaces its name and items. With `expected_revision`
    // the write is refused as a conflict unless the list is still at
    // that revision -- or, for 0, does not exist yet; without, it is written
    // whatever changed meanwhile.
    [[nodiscard]] core::Result<EngineListSummary>
    save_engine_list(const core::StableId& id, std::string_view name, EngineListKind kind,
                     const std::vector<EngineListItem>& items,
                     std::optional<std::uint64_t> expected_revision, std::int64_t now_ms);
    // Applies `edits` in order to the list at `expected_revision`,
    // with its name or kind when given -- "Save" is a change of kind -- in
    // one transaction, and answers the list as it is afterwards -- its items
    // only `with_items`, as reading a long one back costs. Refused
    // as a conflict at any other revision, as not_found without the list,
    // and as apply_list_edits refuses; nothing is written then.
    [[nodiscard]] core::Result<EngineList>
    edit_engine_list(const core::StableId& id, std::uint64_t expected_revision,
                     const std::vector<ListEdit>& edits, std::int64_t now_ms,
                     std::optional<std::string_view> name = std::nullopt,
                     std::optional<EngineListKind> kind = std::nullopt, bool with_items = true);
    [[nodiscard]] core::Result<EngineListSummary>
    rename_engine_list(const core::StableId& id, std::string_view name,
                       std::optional<std::uint64_t> expected_revision, std::int64_t now_ms);
    // False when there was no such list. A saved list's draft goes with it.
    [[nodiscard]] core::Result<bool>
    delete_engine_list(const core::StableId& id, std::optional<std::uint64_t> expected_revision);
    // The list's revision and the path of each of `entries`, in
    // that order; nothing for an entry it does not hold. Not found without
    // the list.
    [[nodiscard]] core::Result<std::pair<std::uint64_t, std::vector<std::optional<std::string>>>>
    engine_list_entry_paths(const core::StableId& id,
                            const std::vector<core::StableId>& entries) const;
    // The draft of the saved list `of` -- the one there is, or a
    // new working list `id` with its name and entries, entry identities
    // kept, begun at its revision. Refused as not_found without the list and
    // as invalid_argument for one that is not saved.
    [[nodiscard]] core::Result<EngineListSummary>
    draft_engine_list(const core::StableId& of, const core::StableId& id, std::int64_t now_ms);
    // Writes the draft `id` -- its name and entries -- to the saved list it
    // drafts, and deletes the draft, answering the saved list. Refused as a
    // conflict when the saved list moved on since the draft began, unless
    // `force`; as not_found when it is gone; as invalid_argument for a list
    // that is no draft.
    [[nodiscard]] core::Result<EngineListSummary>
    commit_engine_list_draft(const core::StableId& id, bool force, std::int64_t now_ms);
    // Files moved or renamed. Every entry of every list naming a
    // `from` names its `to` instead, in one transaction; each list changed
    // gets a new revision, and is returned.
    [[nodiscard]] core::Result<std::vector<EngineListSummary>>
    relocate_engine_list_paths(const std::vector<std::pair<std::string, std::string>>& moves,
                               std::int64_t now_ms);
    // Files that have left this machine for good. Every entry of a working
    // list naming one goes, but `playing`, in one transaction; each list
    // changed gets a new revision, and is returned. A saved list, and the
    // draft of one, keep theirs: they are not shortened unasked.
    [[nodiscard]] core::Result<std::vector<EngineListSummary>>
    drop_engine_list_paths(const std::vector<std::string>& raw_paths, const core::StableId& playing,
                           std::int64_t now_ms);

  private:
    explicit ListRepository(std::unique_ptr<StateDatabase> connection);

    std::unique_ptr<StateDatabase> connection_;
};

} // namespace trackknife::persistence
