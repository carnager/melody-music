// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/cancellation.hpp"
#include "trackknife/core/local_sources.hpp"
#include "trackknife/metadata/artwork_write_plan.hpp"
#include "trackknife/musicbrainz/web_service.hpp"
#include "trackknife/operations/artwork_apply.hpp"

#include <QByteArray>
#include <QString>

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace trackknife::bench {

struct MetadataArtworkScopeSource {
    std::string raw_path;
    std::optional<core::LocalSourceRevision> captured_revision;
    QString label;
    std::vector<std::size_t> occurrence_indexes;
    std::size_t occurrence_count{1U};
    bool captured_revision_consistent{true};

    friend bool operator==(const MetadataArtworkScopeSource&,
                           const MetadataArtworkScopeSource&) = default;
};

using ArtworkWritePlanApplier = std::function<core::Result<operations::ArtworkApplyResult>(
    const metadata::ArtworkWritePlan&, const operations::MetadataApplyProgressCallback&,
    const core::CancellationToken&)>;
using ArtworkWritePlanApplierFactory = std::function<ArtworkWritePlanApplier()>;
using ArtworkApplyObserver = std::function<void(const operations::ArtworkApplyResult&)>;

// Bench-injected Cover Art Archive boundary: the listing
// for one release, paced cached byte downloads, and local storage of
// verified PNG/JPEG bytes ready for review. All-empty means cover fetching
// is unavailable.
struct ArtworkCoverArtService {
    std::function<void(const QString& release_id,
                       std::function<void(core::Result<musicbrainz::CoverArtListing>)>)>
        fetch_listing;
    std::function<void(const QString& url, std::function<void(core::Result<QByteArray>)>)>
        fetch_bytes;
    std::function<core::Result<QString>(const QString& identity, const QByteArray& bytes)>
        store_image;
};

} // namespace trackknife::bench
