// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/cancellation.hpp"
#include "trackknife/core/result.hpp"
#include "trackknife/metadata/staged_selection.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace trackknife::metadata {

enum class StagedMetadataPatchKind : std::uint8_t {
    replace_values,
    remove_field,
};

// A patch addresses one occurrence and one field in an immutable staged
// selection. An empty replacement is deliberately not removal: callers must
// use remove_field so previews never infer destructive intent from a value.
struct StagedMetadataPatch {
    std::size_t item_index{0U};
    std::size_t field_index{0U};
    StagedMetadataPatchKind kind{StagedMetadataPatchKind::replace_values};
    std::vector<std::string> values;

    friend bool operator==(const StagedMetadataPatch&, const StagedMetadataPatch&) = default;
};

struct StagedMetadataPatchLimits {
    std::size_t patches{100'000U};
    std::size_t values_per_patch{16'384U};
    std::size_t total_text_bytes{64U * 1'024U * 1'024U};
};

struct StagedMetadataFieldProjection {
    MetadataSelectionFieldState state{MetadataSelectionFieldState::missing};
    std::size_t present_item_count{0U};
    std::size_t staged_item_count{0U};
    // Populated only when state is common. This is the exact ordered result,
    // including duplicates and explicit empty strings.
    std::vector<std::string> common_values;

    friend bool operator==(const StagedMetadataFieldProjection&,
                           const StagedMetadataFieldProjection&) = default;
};

// Sparse in-memory draft over a StagedMetadataSelection. It does not mutate
// the baseline document and has no filesystem/write behavior.
class StagedMetadataPatchSet final {
  public:
    explicit StagedMetadataPatchSet(StagedMetadataPatchLimits limits = {});

    [[nodiscard]] core::Result<bool> replace_values(const StagedMetadataSelection& selection,
                                                    std::size_t item_index, std::size_t field_index,
                                                    std::vector<std::string> values);
    [[nodiscard]] core::Result<bool> remove_field(const StagedMetadataSelection& selection,
                                                  std::size_t item_index, std::size_t field_index);
    [[nodiscard]] core::Result<bool> revert(const StagedMetadataSelection& selection,
                                            std::size_t item_index, std::size_t field_index);
    void clear();

    [[nodiscard]] const StagedMetadataPatch* patch(std::size_t item_index,
                                                   std::size_t field_index) const noexcept;
    // Read-only views in item and field order. Keep a copy of the patch set
    // when the draft may change during iteration. Edits detach on write.
    auto ordered() const&& = delete;
    auto for_item(std::size_t) const&& = delete;
    [[nodiscard]] auto ordered() const& {
        return std::views::values(std::as_const(state_->patches));
    }
    [[nodiscard]] auto for_item(std::size_t item) const& {
        const auto& edits = state_->patches;
        return std::views::values(std::ranges::subrange{
            edits.lower_bound({item, 0U}),
            edits.upper_bound({item, std::numeric_limits<std::size_t>::max()})});
    }

    [[nodiscard]] StagedMetadataFieldProjection
    project_field(const StagedMetadataSelection& selection, std::size_t field_index) const;
    [[nodiscard]] core::Result<std::vector<StagedMetadataFieldProjection>>
    project_items(const StagedMetadataSelection& selection,
                  std::span<const std::size_t> item_indexes,
                  const core::CancellationToken& cancellation = {}) const;

    [[nodiscard]] std::size_t patch_count() const noexcept { return state_->patches.size(); }
    [[nodiscard]] std::size_t field_patch_count(std::size_t field_index) const noexcept;
    [[nodiscard]] std::size_t total_text_bytes() const noexcept { return state_->total_text_bytes; }
    [[nodiscard]] bool empty() const noexcept { return state_->patches.empty(); }

  private:
    using Key = std::pair<std::size_t, std::size_t>;

    struct State {
        std::map<Key, StagedMetadataPatch> patches;
        std::map<std::size_t, std::size_t> field_patch_counts;
        std::size_t total_text_bytes{0U};
    };

    [[nodiscard]] core::Result<void> validate_cell(const StagedMetadataSelection& selection,
                                                   std::size_t item_index,
                                                   std::size_t field_index) const;
    [[nodiscard]] core::Result<bool> store_patch(const StagedMetadataSelection& selection,
                                                 StagedMetadataPatch patch);
    [[nodiscard]] static std::size_t text_bytes(const StagedMetadataPatch& patch) noexcept;
    void detach();

    StagedMetadataPatchLimits limits_;
    std::shared_ptr<State> state_;
};

// A written row already has its edits. A conversion keeps the draft on
// the new file. All other rows must still name their original file.
enum class MetadataReread : std::uint8_t { original, changed, written, converted };

// Carry a provisional draft onto the selection read from the files. Match
// rows by position and fields by name, adding missing fields as needed.
// Edits that now make no change are dropped and counted.
struct CarriedMetadataPatches {
    StagedMetadataPatchSet patches;
    std::size_t carried{0U};
    std::size_t dropped{0U};
};
[[nodiscard]] core::Result<CarriedMetadataPatches>
carry_staged_patches(const StagedMetadataSelection& from, const StagedMetadataPatchSet& patches,
                     StagedMetadataSelection& onto, std::span<const MetadataReread> rows = {});

} // namespace trackknife::metadata
