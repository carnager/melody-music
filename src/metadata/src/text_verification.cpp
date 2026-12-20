// SPDX-License-Identifier: GPL-3.0-only

#include "text_writer_detail.hpp"

#include <map>

namespace trackknife::metadata::text_writer_detail {
namespace {

using EffectiveText = std::map<std::string, std::vector<std::string>>;

struct EffectiveNativeTextField {
    std::string canonical_name;
    std::vector<std::string> values;

    friend bool operator==(const EffectiveNativeTextField&,
                           const EffectiveNativeTextField&) = default;
};

using EffectiveNativeText = std::map<std::string, EffectiveNativeTextField>;

[[nodiscard]] EffectiveText effective_text(const MetadataDocument& document) {
    EffectiveText result;
    for (auto& field : document.effective_fields()) {
        result.emplace(std::move(field.canonical_name), std::move(field.values));
    }
    return result;
}

[[nodiscard]] EffectiveNativeText effective_native_text(const MetadataDocument& document) {
    EffectiveNativeText result;
    for (auto& field : document.effective_native_fields()) {
        result.emplace(canonicalize_native_field_name(field.native_name),
                       EffectiveNativeTextField{.canonical_name = std::move(field.canonical_name),
                                                .values = std::move(field.values)});
    }
    return result;
}

} // namespace

[[nodiscard]] core::Result<void>
verify_text_result(const std::string_view format_label, const MetadataDocument& before,
                   const MetadataDocument& after, const MetadataWritePlanSource& source_plan,
                   const std::string& prepared_raw_path, const bool paired_totals,
                   const CheckedSeparately checked) {
    auto expected = effective_native_text(before);
    for (const auto& change : source_plan.changes) {
        const auto& intent = change.intents.front();
        if (change.exact_native_name) {
            const auto targets = exact_native_targets(change, paired_totals);
            for (const auto& target : targets) {
                expected.erase(target);
            }
            if (intent.kind == StagedMetadataPatchKind::replace_values) {
                auto mapping =
                    map_flac_text_field(change.canonical_name, change.display_name,
                                        mapping_native_name(change), intent.kind, intent.values);
                if (!mapping) {
                    return std::unexpected(std::move(mapping.error()));
                }
                // A pair-member target writes both spellings and the reread
                // load rule surfaces only the pair primary.
                const auto paired = paired_totals
                                        ? paired_flac_property_names(change.canonical_name)
                                        : std::vector<std::string>{};
                const auto& property_name =
                    targets.size() > 1U ? paired.front() : mapping->property_name;
                const auto identity = resolve_text_property_identity(property_name);
                expected[canonicalize_native_field_name(property_name)] = EffectiveNativeTextField{
                    .canonical_name = identity.canonical_name, .values = intent.values};
            }
            continue;
        }
        std::erase_if(expected, [&change](const auto& entry) {
            const auto identity = resolve_text_property_identity(entry.first);
            return identity.conventional && identity.canonical_name == change.canonical_name;
        });
        if (intent.kind == StagedMetadataPatchKind::replace_values) {
            auto mapping =
                map_flac_text_field(change.canonical_name, change.display_name,
                                    mapping_native_name(change), intent.kind, intent.values);
            if (!mapping) {
                return std::unexpected(std::move(mapping.error()));
            }
            // Paired identities are written under every paired spelling, but
            // the reread applies the Picard load rule and surfaces only the
            // primary; expect exactly that primary.
            const auto paired = paired_totals ? paired_flac_property_names(change.canonical_name)
                                              : std::vector<std::string>{};
            const auto& property_name = paired.empty() ? mapping->property_name : paired.front();
            const auto identity = resolve_text_property_identity(property_name);
            expected[canonicalize_native_field_name(property_name)] = EffectiveNativeTextField{
                .canonical_name = identity.canonical_name, .values = intent.values};
        }
    }
    // The same objects, in any order: none lost, none gained. Order is not
    // metadata, and an ID3 frame TagLib cannot rebuild is put back last.
    const auto objects = [checked](const MetadataDocument& document) {
        std::vector<std::string_view> identities;
        identities.reserve(document.unsupported_native_objects.size());
        for (const auto& object : document.unsupported_native_objects) {
            const auto& id = object.identity;
            if (checked == CheckedSeparately::pictures &&
                (id == "covr" || id == "APIC" || id.starts_with("APIC:"))) {
                continue;
            }
            if (checked == CheckedSeparately::popularimeter && id.starts_with("POPM")) {
                continue;
            }
            identities.emplace_back(id);
        }
        std::ranges::sort(identities);
        return identities;
    };
    if (objects(before) != objects(after)) {
        return std::unexpected(writer_error(core::ErrorCode::conflict,
                                            "prepared " + std::string{format_label} +
                                                " changed unsupported native metadata identities",
                                            source_plan.raw_path, prepared_raw_path));
    }
    if (const auto reread = effective_native_text(after); expected != reread) {
        // Which fields: a refusal that says only "differs" cannot be acted on.
        std::string fields;
        std::size_t named = 0U;
        const auto name = [&fields, &named](const std::string& field, const char* how) {
            if (named++ < 8U) {
                fields += (fields.empty() ? "" : ", ") + field + " " + how;
            }
        };
        for (const auto& [field, value] : expected) {
            const auto found = reread.find(field);
            if (found == reread.end()) {
                name(field, "lost");
            } else if (found->second != value) {
                name(field, "changed");
            }
        }
        for (const auto& [field, value] : reread) {
            if (!expected.contains(field)) {
                name(field, "appeared");
            }
        }
        if (named > 8U) {
            fields += ", and " + std::to_string(named - 8U) + " more";
        }
        auto refused = writer_error(core::ErrorCode::conflict,
                                    "prepared " + std::string{format_label} +
                                        " metadata reread differs from the plan",
                                    source_plan.raw_path, prepared_raw_path);
        refused.context.push_back({.key = "fields", .value = std::move(fields)});
        return std::unexpected(std::move(refused));
    }
    return {};
}

[[nodiscard]] core::Result<void> verify_plan_originals(const std::string_view format_label,
                                                       const MetadataDocument& before,
                                                       const MetadataWritePlanSource& source_plan,
                                                       const std::string& prepared_raw_path) {
    const auto current = effective_text(before);
    const auto current_native = effective_native_text(before);
    for (const auto& change : source_plan.changes) {
        const std::vector<std::string>* values = nullptr;
        if (change.exact_native_name) {
            const auto found = current_native.find(*change.exact_native_name);
            if (found != current_native.end()) {
                values = &found->second.values;
            }
        } else {
            const auto found = current.find(change.canonical_name);
            if (found != current.end()) {
                values = &found->second;
            }
        }
        if ((values != nullptr) != change.original_present ||
            (values && *values != change.original_values)) {
            return std::unexpected(
                writer_error(core::ErrorCode::conflict,
                             "fresh " + std::string{format_label} +
                                 " metadata differs from the previewed original values",
                             source_plan.raw_path, prepared_raw_path));
        }
    }
    return {};
}

} // namespace trackknife::metadata::text_writer_detail
