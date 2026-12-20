// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/metadata/write_plan.hpp"
#include "trackknife/metadata/artwork_write_plan.hpp"

#include "trackknife/metadata/flac_mapping.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <map>
#include <ranges>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace trackknife::metadata {
namespace {

[[nodiscard]] core::Error planner_error(const core::ErrorCode code, std::string message,
                                        const std::string& raw_path = {}) {
    core::Error result{.code = code, .message = std::move(message), .context = {}};
    if (!raw_path.empty()) {
        result.context.push_back({.key = "path", .value = core::escape_raw_path(raw_path)});
    }
    return result;
}

void add_issue(auto& source, const MetadataWritePlanIssueKind kind, core::Error error,
               const std::optional<std::size_t> field_index = std::nullopt,
               std::vector<std::size_t> item_indexes = {}) {
    source.issues.push_back(MetadataWritePlanIssue{
        .kind = kind,
        .error = std::move(error),
        .field_index = field_index,
        .item_indexes = std::move(item_indexes),
        .blocking = true,
    });
}

[[nodiscard]] bool same_intent(const MetadataWritePlanIntent& left,
                               const MetadataWritePlanIntent& right) {
    return left.kind == right.kind && left.values == right.values;
}

// ReplayGain fields on a CUE-bound logical track resolve to a
// sheet rewrite. R128 fields have no CUE convention and stay blocked.
[[nodiscard]] bool is_replay_gain_field(const std::string& canonical_name) {
    return canonical_name == "replaygaintrackgain" || canonical_name == "replaygaintrackpeak" ||
           canonical_name == "replaygainalbumgain" || canonical_name == "replaygainalbumpeak";
}

[[nodiscard]] bool is_non_embedded(const StagedMetadataSelection& selection,
                                   const MetadataWritePlanIntent& intent,
                                   const std::size_t field_index) {
    const auto& name = selection.field(field_index).canonical_name;
    if (selection.source(intent.item_index).logical_track &&
        (is_replay_gain_field(name) || name == "r128trackgain" || name == "r128albumgain")) {
        return true;
    }
    const auto* cell = selection.cell(intent.item_index, field_index);
    return cell != nullptr && cell->provenance != FieldProvenance::embedded;
}

// Why a field cannot be written into the file, in the words the person
// applying the edit can act on: which field, and where its value came from.
[[nodiscard]] std::string non_embedded_reason(const StagedMetadataSelection& selection,
                                              const MetadataWritePlanIntent& intent,
                                              const std::size_t field_index,
                                              const std::string& name) {
    const auto quoted = "\u201c" + name + "\u201d ";
    const auto& field = selection.field(field_index);
    if (selection.source(intent.item_index).logical_track &&
        (field.canonical_name.starts_with("replaygain") ||
         field.canonical_name.starts_with("r128"))) {
        return quoted +
               "belongs to one track inside a larger file, which has nowhere to keep it yet";
    }
    const auto* cell = selection.cell(intent.item_index, field_index);
    switch (cell != nullptr ? cell->provenance : FieldProvenance::embedded) {
    case FieldProvenance::stream:
        return quoted + "is not a tag in this file: it was read from the audio stream, so there "
                        "is nothing here to change";
    case FieldProvenance::cached_snapshot:
        return quoted + "was taken from a stored copy rather than read from the file; reload the "
                        "file and apply again";
    case FieldProvenance::sidecar:
        return quoted + "comes from a file beside this one, not from its tags";
    case FieldProvenance::segment:
        return quoted + "belongs to a chapter or part of the file, which cannot hold tags";
    case FieldProvenance::annotation:
        return quoted + "is Melody's own note, not a tag in the file";
    case FieldProvenance::embedded:
        break;
    }
    return quoted + "cannot be written into this file";
}

[[nodiscard]] core::Result<MetadataWritePlan> cancelled() {
    return core::fail(core::ErrorCode::cancelled, "metadata write-plan revalidation was cancelled");
}

[[nodiscard]] bool is_cue_album_field(const std::string& canonical_name) {
    return canonical_name == "replaygainalbumgain" || canonical_name == "replaygainalbumpeak";
}

// Staged text must already be a number the sheet committer can
// canonicalize: optional +, optional dB suffix on gains, sane ranges.
[[nodiscard]] bool valid_replay_gain_value(const std::string& canonical_name,
                                           std::string_view text) {
    const bool gain =
        canonical_name == "replaygaintrackgain" || canonical_name == "replaygainalbumgain";
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1U);
    }
    if (!text.empty() && text.front() == '+') {
        text.remove_prefix(1U);
    }
    double value = 0.0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || !std::isfinite(value)) {
        return false;
    }
    auto suffix = text.substr(static_cast<std::size_t>(parsed.ptr - text.data()));
    while (!suffix.empty() && (suffix.front() == ' ' || suffix.front() == '\t')) {
        suffix.remove_prefix(1U);
    }
    if (gain &&
        (suffix.starts_with("dB") || suffix.starts_with("db") || suffix.starts_with("DB"))) {
        suffix.remove_prefix(2U);
    }
    while (!suffix.empty() && (suffix.front() == ' ' || suffix.front() == '\t')) {
        suffix.remove_prefix(1U);
    }
    return suffix.empty() && (gain ? std::abs(value) <= 60.0 : value >= 0.0);
}

struct BaselineRevisions {
    std::optional<core::LocalSourceRevision> expected;
    std::vector<std::size_t> missing;
    std::vector<std::size_t> inconsistent;

    void observe(std::size_t item, const std::optional<core::LocalSourceRevision>& revision) {
        if (!revision) {
            missing.push_back(item);
        } else if (!expected) {
            expected = revision;
        } else if (expected != revision) {
            inconsistent.push_back(item);
        }
    }

    template <class Target> void report(Target& target, const std::string& path) {
        // Embedded changes are visited by field and reported once per item.
        // Sheet and sidecar issues retain the original patch order.
        if constexpr (std::same_as<Target, MetadataWritePlanSource>) {
            for (auto* items : {&missing, &inconsistent}) {
                std::ranges::sort(*items);
                items->erase(std::ranges::unique(*items).begin(), items->end());
            }
        }
        constexpr bool cue = std::same_as<Target, MetadataWritePlanCueSheet>;
        target.expected_revision = expected;
        if (!missing.empty()) {
            add_issue(target, MetadataWritePlanIssueKind::missing_baseline_revision,
                      planner_error(core::ErrorCode::conflict,
                                    cue ? "a staged CUE occurrence has no captured sheet revision"
                                        : "a staged occurrence has no captured source revision",
                                    path),
                      std::nullopt, std::move(missing));
        }
        if (!inconsistent.empty()) {
            add_issue(target, MetadataWritePlanIssueKind::inconsistent_baseline_revision,
                      planner_error(core::ErrorCode::conflict,
                                    cue ? "staged CUE occurrences disagree about the sheet revision"
                                        : "staged occurrences disagree about the source revision",
                                    path),
                      std::nullopt, std::move(inconsistent));
        }
    }
};

// Ordered map key for one logical identity inside a physical file.
using IdentityKey = std::tuple<int, int, std::int64_t, std::int64_t>;
[[nodiscard]] IdentityKey identity_key(const StagedLogicalIdentity& identity) {
    return {identity.stream_index.value_or(-1), identity.subsong_index.value_or(-1),
            identity.start_sample.value_or(-1), identity.end_sample.value_or(-1)};
}

// Group references into staged_patches. A field owns its values only once
// the plan is built, even when many occurrences agree on the same edit.
using GainFields = std::map<std::string, std::vector<const StagedMetadataPatch*>>;
struct GainTrack {
    GainFields fields;
    std::vector<std::size_t> occurrences;
};

struct CueEdits {
    BaselineRevisions revisions;
    GainFields album;
    std::map<std::pair<std::size_t, std::size_t>, GainTrack> tracks;
};

struct SidecarEdits {
    BaselineRevisions revisions;
    std::map<IdentityKey, GainTrack> entries;
};

template <class Target>
void validate_gain(Target& target, const std::string& path,
                   const MetadataWritePlanLoudnessField& field) {
    constexpr bool cue = std::same_as<Target, MetadataWritePlanCueSheet>;
    if (field.kind == StagedMetadataPatchKind::replace_values &&
        (field.values.size() != 1U ||
         !valid_replay_gain_value(field.canonical_name, field.values.front()))) {
        add_issue(target, MetadataWritePlanIssueKind::unsupported_field_mapping,
                  planner_error(core::ErrorCode::unsupported,
                                cue ? "a CUE ReplayGain value must be a single number the sheet "
                                      "writer can canonicalize"
                                    : "a sidecar loudness value must be a single number the writer "
                                      "can canonicalize",
                                path),
                  field.field_index, field.item_indexes);
    }
}

template <class Target>
std::vector<MetadataWritePlanLoudnessField> gain_fields(Target& target, const std::string& path,
                                                        const GainFields& groups) {
    constexpr bool cue = std::same_as<Target, MetadataWritePlanCueSheet>;
    std::vector<MetadataWritePlanLoudnessField> fields;
    fields.reserve(groups.size());
    for (const auto& [name, edits] : groups) {
        const auto& first = *edits.front();
        auto& field = fields.emplace_back(MetadataWritePlanLoudnessField{
            .field_index = first.field_index,
            .canonical_name = name,
            .kind = first.kind,
            .values = first.values,
            .item_indexes = {},
        });
        bool conflicting = false;
        for (const auto* edit : edits) {
            field.item_indexes.push_back(edit->item_index);
            conflicting = conflicting || edit->kind != first.kind || edit->values != first.values;
        }
        if (conflicting) {
            add_issue(
                target, MetadataWritePlanIssueKind::conflicting_logical_edits,
                planner_error(core::ErrorCode::conflict,
                              cue ? "staged occurrences disagree about one CUE ReplayGain value"
                                  : "staged occurrences disagree about one sidecar loudness value",
                              path),
                field.field_index, field.item_indexes);
        } else {
            validate_gain(target, path, field);
        }
    }
    return fields;
}

template <class Target>
void revalidate_gain(Target& target, const std::string& path, const MetadataFileAccess& access) {
    constexpr bool cue = std::same_as<Target, MetadataWritePlanCueSheet>;
    auto observed = access.revision(path);
    if (!observed) {
        add_issue(target, MetadataWritePlanIssueKind::source_revalidation_failed,
                  std::move(observed.error()));
        return;
    }
    target.observed_revision = *observed;
    if (target.expected_revision && *target.expected_revision != *observed) {
        add_issue(
            target, MetadataWritePlanIssueKind::source_changed,
            planner_error(core::ErrorCode::conflict,
                          cue ? "the CUE sheet changed after the ReplayGain draft was captured"
                              : "the source changed after the loudness draft was captured",
                          path));
    }
}

} // namespace

std::string_view metadata_write_plan_issue_kind_name(const MetadataWritePlanIssueKind kind) {
    switch (kind) {
    case MetadataWritePlanIssueKind::missing_baseline_revision:
        return "missing baseline revision";
    case MetadataWritePlanIssueKind::inconsistent_baseline_revision:
        return "inconsistent baseline revision";
    case MetadataWritePlanIssueKind::source_revalidation_failed:
        return "source revalidation failed";
    case MetadataWritePlanIssueKind::source_changed:
        return "source changed";
    case MetadataWritePlanIssueKind::physical_source_alias:
        return "physical source alias";
    case MetadataWritePlanIssueKind::conflicting_logical_edits:
        return "conflicting logical edits";
    case MetadataWritePlanIssueKind::unresolved_non_embedded_target:
        return "not a tag in the file";
    case MetadataWritePlanIssueKind::writer_unavailable:
        return "writer unavailable";
    case MetadataWritePlanIssueKind::preservation_unproven:
        return "preservation unproven";
    case MetadataWritePlanIssueKind::unsupported_field_mapping:
        return "unsupported field mapping";
    }
    return "source revalidation failed";
}

bool MetadataWritePlanSource::ready() const noexcept {
    if (artwork && !artwork->ready()) {
        return false;
    }
    return std::ranges::none_of(issues, [](const auto& issue) { return issue.blocking; });
}

std::size_t MetadataWritePlanSource::blocking_issue_count() const noexcept {
    return static_cast<std::size_t>(
        std::ranges::count_if(issues, [](const auto& issue) { return issue.blocking; }));
}

bool MetadataWritePlanCueSheet::ready() const noexcept {
    return std::ranges::none_of(issues, [](const auto& issue) { return issue.blocking; });
}

std::size_t MetadataWritePlanCueSheet::blocking_issue_count() const noexcept {
    return static_cast<std::size_t>(
        std::ranges::count_if(issues, [](const auto& issue) { return issue.blocking; }));
}

bool MetadataWritePlanSidecar::ready() const noexcept {
    return std::ranges::none_of(issues, [](const auto& issue) { return issue.blocking; });
}

std::size_t MetadataWritePlanSidecar::blocking_issue_count() const noexcept {
    return static_cast<std::size_t>(
        std::ranges::count_if(issues, [](const auto& issue) { return issue.blocking; }));
}

bool MetadataWritePlan::ready() const noexcept {
    return (!sources.empty() || !cue_sheets.empty() || !sidecars.empty()) &&
           std::ranges::all_of(sources, &MetadataWritePlanSource::ready) &&
           std::ranges::all_of(cue_sheets, &MetadataWritePlanCueSheet::ready) &&
           std::ranges::all_of(sidecars, &MetadataWritePlanSidecar::ready);
}

std::size_t MetadataWritePlan::blocking_issue_count() const noexcept {
    std::size_t count = 0U;
    for (const auto& source : sources) {
        count += source.blocking_issue_count();
    }
    for (const auto& sheet : cue_sheets) {
        count += sheet.blocking_issue_count();
    }
    for (const auto& sidecar : sidecars) {
        count += sidecar.blocking_issue_count();
    }
    return count;
}

core::Result<MetadataWritePlan> build_metadata_write_plan(
    const StagedMetadataSelection& selection, const StagedMetadataPatchSet& patches,
    const MetadataWritePlanReader& reader, const core::CancellationToken& cancellation,
    const MetadataWritePlanOptions& options) {
    return build_metadata_write_plan(
        selection, patches,
        MetadataFileAccess{.read = reader,
                           .revision =
                               [](const std::string& raw_path) {
                                   return core::observe_local_source_revision(raw_path);
                               },
                           .read_many = {}},
        cancellation, options);
}

core::Result<MetadataWritePlan>
build_metadata_write_plan(const StagedMetadataSelection& selection,
                          const StagedMetadataPatchSet& patches, const MetadataFileAccess& access,
                          const core::CancellationToken& cancellation,
                          const MetadataWritePlanOptions& options) {
    const auto& reader = access.read;
    if (cancellation.is_cancellation_requested()) {
        return cancelled();
    }
    if (!reader || !access.revision) {
        return std::unexpected(planner_error(core::ErrorCode::invalid_argument,
                                             "metadata write-plan reader is not configured"));
    }
    if (patches.empty()) {
        return std::unexpected(planner_error(core::ErrorCode::invalid_argument,
                                             "metadata write plan requires staged changes"));
    }

    MetadataWritePlan plan{.sources = {}, .patch_count = patches.patch_count(), .cue_sheets = {}};
    std::unordered_map<std::string, std::size_t> source_positions;
    source_positions.reserve(std::min(patches.patch_count(), selection.item_count()));
    std::vector<std::unordered_map<std::size_t, std::size_t>> change_positions;
    std::map<std::string, CueEdits> cue_buckets;
    std::map<std::string, SidecarEdits> sidecar_buckets;

    const auto staged_patches = patches.patches();
    for (const auto& patch : staged_patches) {
        if (cancellation.is_cancellation_requested()) {
            return cancelled();
        }
        if (patch.item_index >= selection.item_count() ||
            patch.field_index >= selection.field_count()) {
            return std::unexpected(
                planner_error(core::ErrorCode::invariant,
                              "metadata write plan contains a patch outside its staged selection"));
        }
        const auto& staged_source = selection.source(patch.item_index);
        const auto& name = selection.field(patch.field_index).canonical_name;
        if (is_replay_gain_field(name)) {
            const auto& cue = staged_source.cue_sheet;
            if (cue && staged_source.logical_track) {
                auto& sheet = cue_buckets[cue->raw_cue_path];
                sheet.revisions.observe(patch.item_index, cue->cue_revision);
                auto& fields = is_cue_album_field(name)
                                   ? sheet.album
                                   : sheet.tracks[{cue->file_index, cue->track_index}].fields;
                fields[name].push_back(&patch);
                continue;
            }
            // The sidecar-only policy includes whole files under the empty identity.
            if (!cue && (options.sidecar_loudness ||
                         (staged_source.logical_track && staged_source.logical_identity))) {
                auto& sidecar = sidecar_buckets[staged_source.raw_path];
                sidecar.revisions.observe(patch.item_index, staged_source.source_revision);
                const auto identity =
                    staged_source.logical_identity.value_or(StagedLogicalIdentity{});
                sidecar.entries[identity_key(identity)].fields[name].push_back(&patch);
                continue;
            }
        }
        auto [source_position, inserted] =
            source_positions.emplace(staged_source.raw_path, plan.sources.size());
        if (inserted) {
            plan.sources.push_back(MetadataWritePlanSource{
                .raw_path = staged_source.raw_path,
                .occurrence_indexes = {},
                .expected_revision = std::nullopt,
                .observed_revision = std::nullopt,
                .adapter_name = {},
                .changes = {},
                .issues = {},
            });
            change_positions.emplace_back();
        }
        auto& source = plan.sources[source_position->second];
        auto& positions = change_positions[source_position->second];
        auto [change_position, change_inserted] =
            positions.emplace(patch.field_index, source.changes.size());
        if (change_inserted) {
            const auto& field = selection.field(patch.field_index);
            source.changes.push_back(MetadataWritePlanChange{
                .field_index = patch.field_index,
                .canonical_name = field.canonical_name,
                .display_name = field.display_name,
                .native_name = {},
                .original_present = false,
                .original_values = {},
                .intents = {},
                .conflicting_intents = false,
                .unresolved_non_embedded_target = false,
                .exact_native_name = field.exact_native_name,
            });
        }
        source.changes[change_position->second].intents.push_back(MetadataWritePlanIntent{
            .item_index = patch.item_index,
            .kind = patch.kind,
            .values = patch.values,
        });
    }

    // A write affects every occurrence, even those with no patch of their own.
    for (std::size_t item = 0U; item < selection.item_count(); ++item) {
        const auto& source = selection.source(item);
        const auto found = source_positions.find(source.raw_path);
        if (found != source_positions.end()) {
            plan.sources[found->second].occurrence_indexes.push_back(item);
        }
        if (const auto& cue = source.cue_sheet) {
            const auto sheet = cue_buckets.find(cue->raw_cue_path);
            if (sheet != cue_buckets.end()) {
                auto& tracks = sheet->second.tracks;
                const auto track = tracks.find({cue->file_index, cue->track_index});
                if (track != tracks.end()) {
                    track->second.occurrences.push_back(item);
                }
            }
        }
        if (source.logical_identity) {
            const auto sidecar = sidecar_buckets.find(source.raw_path);
            if (sidecar != sidecar_buckets.end()) {
                auto& entries = sidecar->second.entries;
                const auto entry = entries.find(identity_key(*source.logical_identity));
                if (entry != entries.end()) {
                    entry->second.occurrences.push_back(item);
                }
            }
        }
    }

    for (auto& [path, edits] : cue_buckets) {
        MetadataWritePlanCueSheet sheet;
        sheet.raw_cue_path = path;
        edits.revisions.report(sheet, path);
        sheet.album_fields = gain_fields(sheet, path, edits.album);
        for (auto& [key, track] : edits.tracks) {
            sheet.tracks.push_back({
                .file_index = key.first,
                .track_index = key.second,
                .occurrence_indexes = std::move(track.occurrences),
                .fields = gain_fields(sheet, path, track.fields),
            });
        }
        revalidate_gain(sheet, path, access);
        plan.cue_sheets.push_back(std::move(sheet));
    }

    for (auto& [path, edits] : sidecar_buckets) {
        MetadataWritePlanSidecar sidecar;
        sidecar.raw_audio_path = path;
        edits.revisions.report(sidecar, path);
        for (auto& [key, entry] : edits.entries) {
            auto fields = gain_fields(sidecar, path, entry.fields);
            const auto& first = selection.source(fields.front().item_indexes.front());
            sidecar.entries.push_back({
                .identity = first.logical_identity.value_or(StagedLogicalIdentity{}),
                .occurrence_indexes = std::move(entry.occurrences),
                .fields = std::move(fields),
                .true_peak = options.true_peak_loudness,
            });
        }
        revalidate_gain(sidecar, path, access);
        plan.sidecars.push_back(std::move(sidecar));
    }

    for (auto& source : plan.sources) {
        BaselineRevisions revisions;
        for (const auto& change : source.changes) {
            for (const auto& intent : change.intents) {
                revisions.observe(intent.item_index,
                                  selection.source(intent.item_index).source_revision);
            }
        }
        revisions.report(source, source.raw_path);

        for (auto& change : source.changes) {
            const auto& first = change.intents.front();
            change.conflicting_intents =
                std::ranges::any_of(change.intents, [&first](const auto& intent) {
                    return !same_intent(first, intent);
                });
            std::vector<std::size_t> intent_items;
            intent_items.reserve(change.intents.size());
            for (const auto& intent : change.intents) {
                intent_items.push_back(intent.item_index);
                change.unresolved_non_embedded_target =
                    change.unresolved_non_embedded_target ||
                    is_non_embedded(selection, intent, change.field_index);
            }
            if (change.conflicting_intents) {
                add_issue(source, MetadataWritePlanIssueKind::conflicting_logical_edits,
                          planner_error(
                              core::ErrorCode::conflict,
                              "logical occurrences stage different results for one physical field",
                              source.raw_path),
                          change.field_index, intent_items);
            }
            if (change.unresolved_non_embedded_target) {
                const auto blocked = std::ranges::find_if(change.intents, [&](const auto& intent) {
                    return is_non_embedded(selection, intent, change.field_index);
                });
                const auto& name =
                    change.display_name.empty() ? change.canonical_name : change.display_name;
                add_issue(source, MetadataWritePlanIssueKind::unresolved_non_embedded_target,
                          planner_error(
                              core::ErrorCode::unsupported,
                              non_embedded_reason(selection, *blocked, change.field_index, name),
                              source.raw_path),
                          change.field_index, std::move(intent_items));
            }
        }
        for (std::size_t left = 0U; left < source.changes.size(); ++left) {
            for (std::size_t right = left + 1U; right < source.changes.size(); ++right) {
                const auto& first = source.changes[left];
                const auto& second = source.changes[right];
                if (first.canonical_name != second.canonical_name) {
                    continue;
                }
                if (first.exact_native_name && second.exact_native_name &&
                    *first.exact_native_name != *second.exact_native_name) {
                    continue;
                }
                if (first.exact_native_name != second.exact_native_name) {
                    const auto& exact = first.exact_native_name ? first : second;
                    const auto& logical = first.exact_native_name ? second : first;
                    const auto identity = resolve_text_property_identity(*exact.exact_native_name);
                    if (!identity.conventional ||
                        identity.canonical_name != logical.canonical_name) {
                        continue;
                    }
                }
                add_issue(source, MetadataWritePlanIssueKind::conflicting_logical_edits,
                          planner_error(core::ErrorCode::conflict,
                                        "logical and exact-native edits overlap one physical "
                                        "metadata field",
                                        source.raw_path));
            }
        }
    }

    // Every source read again, as it is now, to check nothing changed since
    // the draft: through read_many where the access has it, a batch a
    // request, rather than one request a file.
    std::unordered_map<std::string, core::Result<LocalMetadataRead>> prefetched;
    if (access.read_many) {
        std::vector<std::string> paths;
        paths.reserve(plan.sources.size());
        for (const auto& source : plan.sources) {
            paths.push_back(source.raw_path);
        }
        for (std::size_t first = 0; first < paths.size(); first += metadata_capture_batch) {
            if (cancellation.is_cancellation_requested()) {
                return cancelled();
            }
            const auto last = std::min(paths.size(), first + metadata_capture_batch);
            const std::vector<std::string> batch{paths.begin() + static_cast<std::ptrdiff_t>(first),
                                                 paths.begin() + static_cast<std::ptrdiff_t>(last)};
            auto results = access.read_many(batch, cancellation);
            if (!results) {
                if (results.error().code == core::ErrorCode::cancelled ||
                    cancellation.is_cancellation_requested()) {
                    return cancelled();
                }
                return std::unexpected(std::move(results.error()));
            }
            if (results->size() != batch.size()) {
                return std::unexpected(planner_error(core::ErrorCode::backend,
                                                     "a batch of files was answered in part",
                                                     batch.front()));
            }
            for (std::size_t index = 0; index < batch.size(); ++index) {
                prefetched.insert_or_assign(batch[index], std::move((*results)[index]));
            }
        }
    }
    for (auto& source : plan.sources) {
        if (cancellation.is_cancellation_requested()) {
            return cancelled();
        }
        auto read = [&]() -> core::Result<LocalMetadataRead> {
            if (const auto found = prefetched.find(source.raw_path); found != prefetched.end()) {
                return std::move(found->second);
            }
            return reader(source.raw_path, cancellation);
        }();
        if (!read) {
            if (read.error().code == core::ErrorCode::cancelled ||
                cancellation.is_cancellation_requested()) {
                return cancelled();
            }
            add_issue(source, MetadataWritePlanIssueKind::source_revalidation_failed,
                      std::move(read.error()));
            continue;
        }
        if (read->raw_path != source.raw_path) {
            add_issue(source, MetadataWritePlanIssueKind::source_revalidation_failed,
                      planner_error(core::ErrorCode::invariant,
                                    "metadata reader returned a different raw source path",
                                    source.raw_path));
            continue;
        }
        source.observed_revision = read->source_revision;
        source.adapter_name = read->adapter_name;
        // Renumbered by the client, it is the file the draft saw,
        // expected from here on as it is now.
        if (source.expected_revision &&
            core::same_file(source.raw_path, *source.expected_revision, read->source_revision)) {
            source.expected_revision = read->source_revision;
        }
        if (source.expected_revision && *source.expected_revision != read->source_revision) {
            add_issue(source, MetadataWritePlanIssueKind::source_changed,
                      planner_error(core::ErrorCode::conflict,
                                    "the source changed after the metadata draft was captured",
                                    source.raw_path));
        }

        const auto effective = read->document.effective_fields();
        const auto effective_native = read->document.effective_native_fields();
        std::unordered_map<std::string, const EffectiveMetadataField*> effective_positions;
        effective_positions.reserve(effective.size());
        for (const auto& field : effective) {
            effective_positions.emplace(field.canonical_name, &field);
        }
        for (auto& change : source.changes) {
            if (change.exact_native_name) {
                const auto found =
                    std::ranges::find_if(effective_native, [&change](const auto& field) {
                        return canonicalize_native_field_name(field.native_name) ==
                               *change.exact_native_name;
                    });
                if (found != effective_native.end()) {
                    change.original_present = true;
                    change.native_name = found->native_name;
                    change.original_values = found->values;
                }
            } else if (const auto found = effective_positions.find(change.canonical_name);
                       found != effective_positions.end()) {
                change.original_present = true;
                change.native_name = found->second->native_name;
                change.original_values = found->second->values;
            }
        }

        // A file being written drops its empty values -- a field
        // with no value, or the empty values beside others. They hold
        // nothing, and some formats cannot write them back; kept, a single
        // empty field left by another tagger made the whole file untaggable.
        // Each is a change of its own, to that exact spelling, so the reread
        // after the write checks it like any other.
        if (!source.changes.empty() && !source.occurrence_indexes.empty()) {
            std::unordered_set<std::string> touched_logical;
            std::unordered_set<std::string> touched_native;
            for (const auto& change : source.changes) {
                if (change.exact_native_name) {
                    touched_native.insert(*change.exact_native_name);
                } else {
                    touched_logical.insert(change.canonical_name);
                }
            }
            for (const auto& field : effective_native) {
                const auto native = canonicalize_native_field_name(field.native_name);
                const auto empty = [](const std::string& value) { return value.empty(); };
                if (touched_logical.contains(field.canonical_name) ||
                    touched_native.contains(native) ||
                    (!field.values.empty() && std::ranges::none_of(field.values, empty))) {
                    continue;
                }
                std::optional<std::size_t> field_index;
                for (std::size_t index = 0U; index < selection.field_count(); ++index) {
                    if (selection.field(index).canonical_name == field.canonical_name) {
                        field_index = index;
                        if (selection.field(index).exact_native_name == native) {
                            break;
                        }
                    }
                }
                if (!field_index) {
                    continue;
                }
                std::vector<std::string> kept;
                std::ranges::copy_if(field.values, std::back_inserter(kept),
                                     [](const std::string& value) { return !value.empty(); });
                const auto kind = kept.empty() ? StagedMetadataPatchKind::remove_field
                                               : StagedMetadataPatchKind::replace_values;
                source.changes.push_back(MetadataWritePlanChange{
                    .field_index = *field_index,
                    .canonical_name = field.canonical_name,
                    .display_name = field.native_name,
                    .native_name = field.native_name,
                    .original_present = true,
                    .original_values = field.values,
                    .intents = {MetadataWritePlanIntent{
                        .item_index = source.occurrence_indexes.front(),
                        .kind = kind,
                        .values = std::move(kept),
                    }},
                    .conflicting_intents = false,
                    .unresolved_non_embedded_target = false,
                    .exact_native_name = native,
                });
                touched_native.insert(native);
            }
        }

        // An adapter that cannot take a safe tag write still
        // gets its ReplayGain — clean conventional REPLAYGAIN_* changes
        // divert into the file's loudness sidecar as a whole-file entry.
        // Everything else keeps the visible writer block below.
        const auto tag_write_safe = read->capabilities.fields_writable &&
                                    read->capabilities.unknown_data_preserved_on_write;
        if (!tag_write_safe && source.ready()) {
            std::vector<MetadataWritePlanLoudnessField> diverted;
            std::erase_if(source.changes, [&diverted](const MetadataWritePlanChange& change) {
                if (change.conflicting_intents || change.exact_native_name ||
                    change.intents.empty() || !is_replay_gain_field(change.canonical_name)) {
                    return false;
                }
                MetadataWritePlanLoudnessField field{
                    .field_index = change.field_index,
                    .canonical_name = change.canonical_name,
                    .kind = change.intents.front().kind,
                    .values = change.intents.front().values,
                    .item_indexes = {},
                };
                for (const auto& intent : change.intents) {
                    field.item_indexes.push_back(intent.item_index);
                }
                diverted.push_back(std::move(field));
                return true;
            });
            if (!diverted.empty()) {
                auto sidecar_position = std::ranges::find(
                    plan.sidecars, source.raw_path, &MetadataWritePlanSidecar::raw_audio_path);
                if (sidecar_position == plan.sidecars.end()) {
                    plan.sidecars.push_back(MetadataWritePlanSidecar{
                        .raw_audio_path = source.raw_path,
                        .expected_revision = source.expected_revision,
                        .observed_revision = read->source_revision,
                        .entries = {},
                        .issues = {},
                    });
                    sidecar_position = std::prev(plan.sidecars.end());
                } else if (sidecar_position->expected_revision != source.expected_revision) {
                    add_issue(*sidecar_position,
                              MetadataWritePlanIssueKind::inconsistent_baseline_revision,
                              planner_error(core::ErrorCode::conflict,
                                            "staged occurrences disagree about the source revision",
                                            source.raw_path));
                }
                for (const auto& field : diverted) {
                    validate_gain(*sidecar_position, source.raw_path, field);
                }
                const auto whole_file = std::ranges::find_if(
                    sidecar_position->entries, [](const MetadataWritePlanSidecarEntry& entry) {
                        return entry.identity == StagedLogicalIdentity{};
                    });
                if (whole_file == sidecar_position->entries.end()) {
                    sidecar_position->entries.push_back(MetadataWritePlanSidecarEntry{
                        .identity = {},
                        .occurrence_indexes = source.occurrence_indexes,
                        .fields = std::move(diverted),
                        .true_peak = options.true_peak_loudness,
                    });
                } else {
                    whole_file->fields.insert(whole_file->fields.end(),
                                              std::make_move_iterator(diverted.begin()),
                                              std::make_move_iterator(diverted.end()));
                }
            }
            if (source.changes.empty()) {
                // The whole draft moved to the sidecar; the tag plan no
                // longer owns this source.
                continue;
            }
        }

        if (!read->capabilities.fields_writable) {
            add_issue(source, MetadataWritePlanIssueKind::writer_unavailable,
                      planner_error(core::ErrorCode::unsupported,
                                    "the selected metadata adapter has no proven field writer",
                                    source.raw_path));
        }
        if (!read->capabilities.unknown_data_preserved_on_write) {
            add_issue(source, MetadataWritePlanIssueKind::preservation_unproven,
                      planner_error(core::ErrorCode::unsupported,
                                    "unknown container data preservation is not proven",
                                    source.raw_path));
        }
        if (read->adapter_name == "taglib-flac-v1" || read->adapter_name == "taglib-wavpack-v1" ||
            read->adapter_name == "taglib-mpeg-v1") {
            for (const auto& change : source.changes) {
                if (change.intents.empty() || change.conflicting_intents) {
                    continue;
                }
                const auto& intent = change.intents.front();
                if (change.exact_native_name && !change.original_present) {
                    if (intent.kind == StagedMetadataPatchKind::remove_field) {
                        add_issue(
                            source, MetadataWritePlanIssueKind::source_changed,
                            planner_error(core::ErrorCode::conflict,
                                          "the exact native metadata field is no longer present",
                                          source.raw_path),
                            change.field_index);
                        continue;
                    }
                }
                const auto mapping_native_name =
                    change.exact_native_name && change.native_name.empty()
                        ? std::string_view{change.display_name}
                        : std::string_view{change.native_name};
                auto mapping = map_flac_text_field(change.canonical_name, change.display_name,
                                                   mapping_native_name, intent.kind, intent.values);
                if (!mapping) {
                    auto mapping_error = std::move(mapping.error());
                    mapping_error.context.push_back(
                        {.key = "path", .value = core::escape_raw_path(source.raw_path)});
                    add_issue(source, MetadataWritePlanIssueKind::unsupported_field_mapping,
                              std::move(mapping_error), change.field_index, [&change] {
                                  std::vector<std::size_t> indexes;
                                  indexes.reserve(change.intents.size());
                                  for (const auto& item : change.intents) {
                                      indexes.push_back(item.item_index);
                                  }
                                  return indexes;
                              }());
                }
            }
        }
    }

    std::map<std::pair<std::uint64_t, std::uint64_t>, std::vector<std::size_t>> physical_sources;
    for (std::size_t index = 0U; index < plan.sources.size(); ++index) {
        const auto& revision = plan.sources[index].observed_revision;
        if (revision) {
            physical_sources[{revision->device, revision->inode}].push_back(index);
        }
    }
    for (const auto& [identity, aliases] : physical_sources) {
        static_cast<void>(identity);
        if (aliases.size() < 2U) {
            continue;
        }
        for (const auto source_index : aliases) {
            auto& source = plan.sources[source_index];
            add_issue(source, MetadataWritePlanIssueKind::physical_source_alias,
                      planner_error(core::ErrorCode::conflict,
                                    "another staged raw path resolves to the same physical source",
                                    source.raw_path));
        }
    }

    // Sources whose entire draft diverted to the sidecar no
    // longer belong to the tag plan.
    std::erase_if(plan.sources,
                  [](const MetadataWritePlanSource& source) { return source.changes.empty(); });
    return plan;
}

core::Result<MetadataWritePlan> revalidate_metadata_write_plan(
    const StagedMetadataSelection& selection, const StagedMetadataPatchSet& patches,
    const core::CancellationToken& cancellation, const MetadataWritePlanOptions& options) {
    return build_metadata_write_plan(
        selection, patches,
        [](const std::string& raw_path, const core::CancellationToken& token) {
            return read_local_metadata(raw_path, token);
        },
        cancellation, options);
}

} // namespace trackknife::metadata
