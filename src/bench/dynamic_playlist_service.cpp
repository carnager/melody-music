// SPDX-License-Identifier: GPL-3.0-only
#include "bench/dynamic_playlist_service.hpp"
#include <QPointer>
#include <utility>

namespace trackknife::bench {
DynamicPlaylistService::DynamicPlaylistService(Pick pick, QObject* parent)
    : QObject(parent), pick_(std::move(pick)) {}

void DynamicPlaylistService::cancel() {
    ++generation_;
    cancellation_.request_cancellation();
    cancellation_ = core::CancellationSource{};
}

void DynamicPlaylistService::refresh(DynamicPlaylistDefinition definition) {
    cancel();
    const auto generation = generation_;
    const bool from_library = definition.source == QStringLiteral("rules");
    emit progress(from_library ? QStringLiteral("Updating from library tags and ratings…")
                               : QStringLiteral("Asking Last.fm…"));
    QPointer<DynamicPlaylistService> self(this);
    pick_(
        std::move(definition), cancellation_.token(),
        [self, generation](const std::size_t done, const std::size_t of) {
            if (self && generation == self->generation_ && of > 0U)
                emit self->progress(
                    QStringLiteral("Matching library tracks: %1 / %2").arg(done).arg(of));
        },
        [self, generation](core::Result<Picked> picked) {
            if (!self || generation != self->generation_)
                return;
            if (!picked) {
                emit self->finished({}, 0, QString::fromStdString(picked.error().message));
                return;
            }
            self->matched_pool_size_ = picked->matched;
            emit self->finished(picked->tracks, static_cast<int>(picked->unmatched), {});
        });
}

} // namespace trackknife::bench
