// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/metadata/document.hpp"

#include <algorithm>
#include <unordered_map>
#include <utility>

namespace trackknife::metadata {
namespace {

[[nodiscard]] unsigned precedence(const FieldProvenance provenance) {
    switch (provenance) {
    case FieldProvenance::cached_snapshot:
        return 0U;
    case FieldProvenance::annotation:
        return 1U;
    case FieldProvenance::embedded:
    case FieldProvenance::stream:
        return 2U;
    case FieldProvenance::segment:
        return 3U;
    case FieldProvenance::sidecar:
        return 4U;
    }
    return 0U;
}

} // namespace

std::string_view field_provenance_name(const FieldProvenance provenance) {
    switch (provenance) {
    case FieldProvenance::cached_snapshot:
        return "cached snapshot";
    case FieldProvenance::annotation:
        return "annotation";
    case FieldProvenance::embedded:
        return "embedded";
    case FieldProvenance::stream:
        return "stream";
    case FieldProvenance::segment:
        return "segment";
    case FieldProvenance::sidecar:
        return "sidecar";
    }
    return "embedded";
}

std::string canonicalize_field_name(const std::string_view name) {
    std::string canonical;
    canonical.reserve(name.size());
    for (const auto character : name) {
        if (character == ' ' || character == '_' || character == '-') {
            continue;
        }
        canonical.push_back(character >= 'A' && character <= 'Z'
                                ? static_cast<char>(character - 'A' + 'a')
                                : character);
    }
    // Explicitly enumerated Picard-paired identities, not similarity: the
    // TRACKTOTAL/TOTALTRACKS and DISCTOTAL/TOTALDISCS spellings carry one
    // meaning, are read as one logical field, and are written together.
    if (canonical == "tracktotal") {
        return "totaltracks";
    }
    if (canonical == "disctotal") {
        return "totaldiscs";
    }
    return canonical;
}

std::string canonicalize_native_field_name(const std::string_view name) {
    std::string canonical{name};
    for (auto& character : canonical) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character - 'A' + 'a');
        }
    }
    return canonical;
}

namespace {

// Native keys keep their separators. Only prefer that spelling when an
// adapter actually exposed it as a separate identity.
const MetadataField* first_winning_field(const MetadataDocument& document, std::string_view name) {
    auto canonical = canonicalize_field_name(name);
    const auto exact = canonicalize_native_field_name(name);
    if (canonical != exact && std::ranges::any_of(document.fields, [&](const auto& field) {
            return field.canonical_name == exact &&
                   canonicalize_native_field_name(field.native_name) == exact;
        })) {
        canonical = exact;
    }

    const MetadataField* best = nullptr;
    for (const auto& field : document.fields) {
        if (field.canonical_name != canonical) {
            continue;
        }
        // An empty overlay shadows lower layers. Its peers can still supply values.
        if (!best || precedence(field.provenance) > precedence(best->provenance) ||
            (best->values.empty() &&
             precedence(field.provenance) == precedence(best->provenance))) {
            best = &field;
        }
    }
    return best;
}

EffectiveMetadataField effective_field(const MetadataField& field) {
    return {field.canonical_name, field.native_name, field.values, field.provenance};
}

void merge_field(EffectiveMetadataField& selected, const MetadataField& field) {
    if (precedence(field.provenance) > precedence(selected.provenance)) {
        selected = effective_field(field);
    } else if (precedence(field.provenance) == precedence(selected.provenance)) {
        selected.values.insert(selected.values.end(), field.values.begin(), field.values.end());
    }
}

std::vector<EffectiveMetadataField> group_fields(const MetadataDocument& document, auto identity) {
    std::vector<EffectiveMetadataField> effective;
    effective.reserve(document.fields.size());
    std::unordered_map<std::string, std::size_t> positions;
    positions.reserve(document.fields.size());
    for (const auto& field : document.fields) {
        const auto& key = identity(field);
        if (key.empty()) {
            continue;
        }
        const auto [position, inserted] = positions.try_emplace(key, effective.size());
        if (inserted) {
            effective.push_back(effective_field(field));
        } else {
            merge_field(effective[position->second], field);
        }
    }
    return effective;
}

} // namespace

std::vector<std::string> MetadataDocument::effective_values(const std::string_view name) const {
    std::vector<std::string> values;
    if (const auto* best = first_winning_field(*this, name)) {
        for (const auto& field : fields) {
            if (field.canonical_name == best->canonical_name &&
                precedence(field.provenance) == precedence(best->provenance)) {
                values.insert(values.end(), field.values.begin(), field.values.end());
            }
        }
    }
    return values;
}

std::optional<std::string>
MetadataDocument::first_effective_value(const std::string_view name) const {
    const auto* best = first_winning_field(*this, name);
    if (!best || best->values.empty()) {
        return std::nullopt;
    }
    return best->values.front();
}

std::vector<EffectiveMetadataField> MetadataDocument::effective_fields() const {
    return group_fields(*this,
                        [](const auto& field) -> const auto& { return field.canonical_name; });
}

std::vector<EffectiveMetadataField> MetadataDocument::effective_native_fields() const {
    return group_fields(
        *this, [](const auto& field) { return canonicalize_native_field_name(field.native_name); });
}

std::optional<EffectiveMetadataField>
MetadataDocument::effective_native_field(const std::string_view native_name) const {
    const auto identity = canonicalize_native_field_name(native_name);
    if (identity.empty()) {
        return std::nullopt;
    }
    std::optional<EffectiveMetadataField> selected;
    for (const auto& field : fields) {
        if (field.native_name.size() != identity.size() ||
            canonicalize_native_field_name(field.native_name) != identity) {
            continue;
        }
        if (selected) {
            merge_field(*selected, field);
        } else {
            selected = effective_field(field);
        }
    }
    return selected;
}

MusicBrainzIdentity project_musicbrainz(const MetadataDocument& document) {
    return MusicBrainzIdentity{
        .artist_ids = document.effective_values("musicbrainz_artistid"),
        .album_artist_ids = document.effective_values("musicbrainz_albumartistid"),
        .recording_ids = document.effective_values("musicbrainz_trackid"),
        .release_track_ids = document.effective_values("musicbrainz_releasetrackid"),
        .release_ids = document.effective_values("musicbrainz_albumid"),
        .release_group_ids = document.effective_values("musicbrainz_releasegroupid"),
        .work_ids = document.effective_values("musicbrainz_workid"),
        .disc_ids = document.effective_values("musicbrainz_discid"),
        .artist_sort_names = document.effective_values("artistsort"),
        .album_artist_sort_names = document.effective_values("albumartistsort"),
        .artist_credits = document.effective_values("artists"),
        .album_artist_credits = document.effective_values("albumartists"),
    };
}

} // namespace trackknife::metadata
