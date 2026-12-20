// SPDX-License-Identifier: GPL-3.0-only

#include "text_copy.hpp"

#include "text_writer_detail.hpp"
#include "trackknife/core/posix.hpp"

#include <algorithm>
#include <cerrno>
#include <fstream>
#include <utility>

namespace trackknife::metadata::text_writer_detail {
namespace {

core::Result<void> validate(const CopyWriter& writer, const MetadataWritePlanSource& plan,
                            const std::string& prepared) {
    const auto invalid = [&](const std::string& reason) {
        return std::unexpected(writer_error(core::ErrorCode::invalid_argument,
                                            "prepared " + std::string{writer.label} + reason,
                                            plan.raw_path, prepared));
    };
    if (plan.raw_path.empty() || prepared.empty() ||
        plan.raw_path.find('\0') != std::string::npos || prepared.find('\0') != std::string::npos) {
        return invalid(" write paths must be nonempty raw paths");
    }
    if (plan.raw_path == prepared) {
        return invalid(" path must differ from the source");
    }
    const bool supported =
        plan.adapter_name == writer.adapter ||
        (!writer.alternate_adapter.empty() && plan.adapter_name == writer.alternate_adapter);
    if (!plan.ready() || !supported || !plan.expected_revision || !plan.observed_revision ||
        *plan.expected_revision != *plan.observed_revision || plan.changes.empty()) {
        auto adapters = std::string{writer.adapter};
        if (!writer.alternate_adapter.empty()) {
            adapters += " or ";
            adapters += writer.alternate_adapter;
        }
        return invalid(" write requires one ready " + adapters + " source plan");
    }
    return validate_text_changes(writer.label, plan, prepared);
}

} // namespace

core::Result<void> validate_text_changes(const std::string_view label,
                                         const MetadataWritePlanSource& plan,
                                         const std::string& prepared) {
    const auto invalid = [&](const std::string& reason) {
        return std::unexpected(writer_error(core::ErrorCode::invalid_argument,
                                            "prepared " + std::string{label} + reason,
                                            plan.raw_path, prepared));
    };
    for (const auto& change : plan.changes) {
        if (change.intents.empty() || change.conflicting_intents ||
            change.unresolved_non_embedded_target) {
            return invalid(" plan contains an unresolved change");
        }
        const auto& first = change.intents.front();
        if (!std::ranges::all_of(change.intents, [&first](const auto& intent) {
                return intent.kind == first.kind && intent.values == first.values;
            })) {
            return invalid(" plan contains conflicting intents");
        }
        auto mapping = map_flac_text_field(change.canonical_name, change.display_name,
                                           mapping_native_name(change), first.kind, first.values);
        if (!mapping) {
            return std::unexpected(std::move(mapping.error()));
        }
    }
    return {};
}

core::Result<PreparedFlacMetadataWrite> prepare_copy(const CopyWriter& writer,
                                                     const MetadataWritePlanSource& plan,
                                                     const std::string& prepared,
                                                     const core::CancellationToken& cancellation) {
    const auto& source = plan.raw_path;
    const auto label = std::string{writer.label};
    if (cancellation.is_cancellation_requested()) {
        return std::unexpected(cancelled(label, source, prepared));
    }
    if (auto valid = validate(writer, plan, prepared); !valid) {
        return std::unexpected(std::move(valid.error()));
    }
    const auto& revision = *plan.observed_revision;
    auto observed = core::observe_local_source_revision(source);
    if (!observed) {
        return std::unexpected(std::move(observed.error()));
    }
    if (*observed != revision) {
        return std::unexpected(writer_error(
            core::ErrorCode::conflict, label + " source changed after the write plan was previewed",
            source, prepared));
    }
    auto before = read_local_metadata(source, cancellation);
    if (!before) {
        return std::unexpected(std::move(before.error()));
    }
    const bool matches = writer.exact_revision
                             ? before->source_revision == revision
                             : core::same_file(source, revision, before->source_revision);
    if (!matches || before->adapter_name != plan.adapter_name) {
        return std::unexpected(
            writer_error(core::ErrorCode::conflict,
                         label + " source no longer matches the previewed adapter and revision",
                         source, prepared));
    }
    if (auto originals = verify_plan_originals(label, before->document, plan, prepared);
        !originals) {
        return std::unexpected(std::move(originals.error()));
    }

    PreparedPathGuard guard{prepared};
    auto mode = copy_source_exclusively(label, source, revision, prepared, cancellation, guard);
    if (!mode) {
        return std::unexpected(std::move(mode.error()));
    }
    if (auto applied = writer.apply(plan, prepared, cancellation); !applied) {
        return std::unexpected(std::move(applied.error()));
    }
    if (core::keep_mode(prepared.c_str(), *mode) != 0) {
        const int error = errno;
        return std::unexpected(system_error("restoring prepared " + label + " permissions failed",
                                            error, source, prepared));
    }
    if (cancellation.is_cancellation_requested()) {
        return std::unexpected(cancelled(label, source, prepared));
    }
    if (auto settled = settle_prepared(prepared, source); !settled) {
        return std::unexpected(std::move(settled.error()));
    }
    auto after = read_local_metadata(prepared, cancellation);
    if (!after) {
        return std::unexpected(std::move(after.error()));
    }
    if (auto verified = writer.verify(plan, prepared, *before, *after, cancellation); !verified) {
        return std::unexpected(std::move(verified.error()));
    }
    auto source_after = core::observe_local_source_revision(source);
    if (!source_after) {
        return std::unexpected(std::move(source_after.error()));
    }
    if (*source_after != revision) {
        return std::unexpected(
            writer_error(core::ErrorCode::conflict,
                         label + " source changed while the prepared copy was being verified",
                         source, prepared));
    }
    if (cancellation.is_cancellation_requested()) {
        return std::unexpected(cancelled(label, source, prepared));
    }

    guard.release();
    return PreparedFlacMetadataWrite{
        .source_raw_path = source,
        .prepared_raw_path = prepared,
        .source_revision = *source_after,
        .prepared_revision = after->source_revision,
        .document = std::move(after->document),
        .field_change_count = plan.changes.size(),
    };
}

core::Result<std::vector<unsigned char>> read_file_bytes(std::string_view kind,
                                                         const std::string& path,
                                                         const std::string& source,
                                                         const std::string& prepared) {
    std::ifstream input{path, std::ios::binary | std::ios::ate};
    if (!input) {
        return std::unexpected(writer_error(
            core::ErrorCode::io, "opening " + std::string{kind} + " file for verification failed",
            source, prepared));
    }
    const auto size = input.tellg();
    if (size < 0) {
        return std::unexpected(writer_error(core::ErrorCode::io,
                                            "observing " + std::string{kind} + " file size failed",
                                            source, prepared));
    }
    std::vector<unsigned char> bytes(static_cast<std::size_t>(size));
    input.seekg(0);
    if (!bytes.empty() && !input.read(reinterpret_cast<char*>(bytes.data()),
                                      static_cast<std::streamsize>(bytes.size()))) {
        return std::unexpected(writer_error(
            core::ErrorCode::io, "reading " + std::string{kind} + " file for verification failed",
            source, prepared));
    }
    return bytes;
}

} // namespace trackknife::metadata::text_writer_detail
