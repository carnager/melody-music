// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "trackknife/engine/local_catalogue.hpp"
#include "trackknife/operations/metadata_commit.hpp"

#include <iostream>

namespace trackknife::engine {

// Refresh inside the commit, including on recovery and undo.
inline operations::MetadataDependentStateCommitter refresh_after_write(LocalCatalogue& catalogue) {
    return [&catalogue](const operations::MetadataCommitResult& result) {
        return catalogue.refresh({result.source_raw_path}).transform([](std::size_t) {});
    };
}

// Taggers retain the previous file for undo. A rating, CUE sheet or
// sidecar write can release it as soon as the commit succeeds.
inline auto journaled(auto commit, operations::MetadataOperationJournal& journal,
                      LocalCatalogue& catalogue, bool keep_undo = false) {
    return [commit, &journal, refresh = refresh_after_write(catalogue),
            keep_undo](const auto& file, const core::CancellationToken& token) {
        auto result = commit(file, journal, refresh, token);
        if (result && !keep_undo && !result->journal_id.is_nil()) {
            if (auto released = operations::release_metadata_backup(result->journal_id, journal);
                !released) {
                std::cerr << "melodyd: an undo copy was not let go: " << released.error().message
                          << "\n";
            }
        }
        return result;
    };
}

} // namespace trackknife::engine
