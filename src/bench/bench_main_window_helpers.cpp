// SPDX-License-Identifier: GPL-3.0-only

#include "bench/bench_main_window_helpers.hpp"

#include "trackknife/engine/catalogue.hpp"
#include "trackknife/metadata/flac_mapping.hpp"
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <ranges>
#include <unordered_set>

namespace trackknife::bench {

namespace {

// An arrowhead whose tip is at `tip`, pointing along (dx, dy).
void arrowhead(QPainterPath& path, const QPointF tip, const double dx, const double dy) {
    constexpr double back = 2.6;
    constexpr double side = 2.6;
    path.moveTo(tip.x() - dx * back - dy * side, tip.y() - dy * back + dx * side);
    path.lineTo(tip);
    path.lineTo(tip.x() - dx * back + dy * side, tip.y() - dy * back - dx * side);
}

// A loop of two arrows, the shape of repeat, on a 24-unit grid.
void repeatLoop(QPainterPath& path) {
    path.moveTo(4, 12);
    path.lineTo(4, 10);
    path.quadTo(4, 7, 7, 7);
    path.lineTo(20, 7);
    arrowhead(path, {20, 7}, 1, 0);
    path.moveTo(20, 12);
    path.lineTo(20, 14);
    path.quadTo(20, 17, 17, 17);
    path.lineTo(4, 17);
    arrowhead(path, {4, 17}, -1, 0);
}

// Two crossing arrows, the shape of shuffle, between heights top and bottom.
void shuffleArrows(QPainterPath& path, const double top, const double bottom) {
    path.moveTo(3, bottom);
    path.lineTo(7, bottom);
    path.lineTo(15, top);
    path.lineTo(21, top);
    arrowhead(path, {21, top}, 1, 0);
    path.moveTo(3, top);
    path.lineTo(7, top);
    path.lineTo(15, bottom);
    path.lineTo(21, bottom);
    arrowhead(path, {21, bottom}, 1, 0);
}

QPainterPath glyphPath(const ModeGlyph glyph) {
    QPainterPath path;
    switch (glyph) {
    case ModeGlyph::repeat:
        repeatLoop(path);
        break;
    case ModeGlyph::single:
        // A "1": one track.
        path.moveTo(8.5, 8.5);
        path.lineTo(13, 5);
        path.lineTo(13, 19);
        break;
    case ModeGlyph::random:
        shuffleArrows(path, 7, 17);
        break;
    case ModeGlyph::album_random:
        // A record with two arrows out of it: whole albums, shuffled.
        path.addEllipse(QPointF(7, 12), 4.5, 4.5);
        path.addEllipse(QPointF(7, 12), 0.8, 0.8);
        path.moveTo(12.5, 9);
        path.lineTo(15, 7);
        path.lineTo(21, 7);
        arrowhead(path, {21, 7}, 1, 0);
        path.moveTo(12.5, 15);
        path.lineTo(15, 17);
        path.lineTo(21, 17);
        arrowhead(path, {21, 17}, 1, 0);
        break;
    case ModeGlyph::consume:
        // A mouth eating the dots ahead of it: entries go as they play.
        path.moveTo(9, 12);
        path.arcTo(QRectF(2, 5, 14, 14), 35, 290);
        path.closeSubpath();
        path.addEllipse(QPointF(18.5, 12), 0.7, 0.7);
        path.addEllipse(QPointF(22, 12), 0.7, 0.7);
        break;
    }
    return path;
}

} // namespace

QIcon modeIcon(const ModeGlyph glyph, const QPalette& palette) {
    const auto path = glyphPath(glyph);
    QIcon icon;
    for (const auto mode : {QIcon::Normal, QIcon::Disabled, QIcon::Active}) {
        for (const int size : {16, 22, 24, 32, 48}) {
            QPixmap pixmap(size, size);
            pixmap.fill(Qt::transparent);
            QPainter painter(&pixmap);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.scale(static_cast<double>(size) / 24.0, static_cast<double>(size) / 24.0);
            painter.setPen(
                QPen(palette.color(mode == QIcon::Disabled ? QPalette::Disabled : QPalette::Active,
                                   QPalette::ButtonText),
                     1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(path);
            painter.end();
            icon.addPixmap(pixmap, mode);
        }
    }
    return icon;
}

QString trackColumnId(const int logical) {
    const auto found = std::ranges::find(track_column_specs, logical, &TrackColumnSpec::logical);
    return found == track_column_specs.end() ? QString{} : QString::fromLatin1(found->id);
}

int trackColumnLogical(const QString& id) {
    const auto found = std::ranges::find_if(
        track_column_specs, [&id](const auto& spec) { return id == QString::fromLatin1(spec.id); });
    return found == track_column_specs.end() ? -1 : found->logical;
}

QStringList trackColumnIds() {
    QStringList ids;
    ids.reserve(static_cast<qsizetype>(track_column_specs.size()));
    for (const auto& spec : track_column_specs) {
        ids.push_back(QString::fromLatin1(spec.id));
    }
    return ids;
}

QString displayText(const std::string& utf8) {
    return QString::fromUtf8(utf8.data(), static_cast<qsizetype>(utf8.size()));
}

std::string utf8Bytes(const QString& text) {
    const auto encoded = text.toUtf8();
    return {encoded.constData(), static_cast<std::size_t>(encoded.size())};
}

void remove_shadowed_probed_metadata(metadata::MetadataDocument& document) {
    std::unordered_set<std::string> embedded_semantic_names;
    embedded_semantic_names.reserve(document.fields.size());
    for (const auto& field : document.fields) {
        if (field.provenance == metadata::FieldProvenance::embedded) {
            embedded_semantic_names.insert(field.canonical_name);
        }
    }
    std::erase_if(document.fields, [&embedded_semantic_names](const auto& field) {
        if (field.provenance != metadata::FieldProvenance::stream) {
            return false;
        }
        const auto semantic = metadata::stream_tag_alias(field.native_name);
        return semantic && embedded_semantic_names.contains(std::string{*semantic});
    });
}

core::Result<std::vector<LocalTrackRow>>
cached_library_rows(const engine::Catalogue& catalogue, const std::vector<std::string>& paths,
                    const core::CancellationToken& cancellation) {
    auto cached = catalogue.cached_tracks(paths, cancellation);
    if (!cached)
        return std::unexpected(cached.error());
    std::vector<LocalTrackRow> rows;
    rows.reserve(cached->size());
    for (auto& entry : *cached)
        rows.push_back(cached_library_row(std::move(entry)));
    return rows;
}

core::Result<std::vector<std::optional<LocalTrackTechnicals>>>
list_technicals(const engine::Catalogue& catalogue, const std::vector<std::string>& paths,
                const core::CancellationToken& cancellation) {
    auto found = catalogue.technicals(paths, cancellation);
    if (!found) {
        return std::unexpected(std::move(found.error()));
    }
    std::vector<std::optional<LocalTrackTechnicals>> technicals;
    technicals.reserve(found->size());
    for (auto& file : *found) {
        technicals.push_back(file && !file->codec.empty() ? std::optional{LocalTrackTechnicals{
                                                                .codec = std::move(file->codec),
                                                                .sample_rate = file->sample_rate,
                                                                .bits = file->bits,
                                                                .channels = file->channels}}
                                                          : std::nullopt);
    }
    return technicals;
}

LocalTrackRow cached_library_row(persistence::LibraryTrackSnapshot snapshot) {
    LocalTrackRow row;
    row.raw_path = std::move(snapshot.raw_path);
    row.metadata.fields.reserve(snapshot.facts.fields.size());
    for (auto& [name, values] : snapshot.facts.fields) {
        metadata::MetadataField field{.canonical_name = name,
                                      .native_name = name,
                                      .values = {},
                                      .qualifier = {},
                                      .provenance = metadata::FieldProvenance::cached_snapshot};
        for (auto& value : values) {
            field.values.push_back(std::move(value.first));
        }
        row.metadata.fields.push_back(std::move(field));
    }
    row.restoreSnapshotFields();
    if (row.title.empty())
        row.title = std::move(snapshot.facts.title);
    if (row.artist.empty())
        row.artist = std::move(snapshot.facts.artist);
    if (row.album.empty())
        row.album = std::move(snapshot.facts.album);
    if (row.date.empty())
        row.date = std::move(snapshot.facts.date);
    if (snapshot.facts.duration_ms >= 0)
        row.duration_ms = snapshot.facts.duration_ms;
    if (!snapshot.facts.codec.empty()) {
        row.technicals =
            LocalTrackTechnicals{.codec = std::move(snapshot.facts.codec),
                                 .sample_rate = static_cast<int>(snapshot.facts.sample_rate),
                                 .bits = static_cast<int>(snapshot.facts.bits),
                                 .channels = static_cast<int>(snapshot.facts.channels)};
    }
    if (snapshot.facts.rating >= 0) {
        row.rating = static_cast<unsigned>(snapshot.facts.rating);
    }
    row.added = snapshot.facts.added;
    row.album_added = snapshot.facts.album_added;
    if (snapshot.facts.album_rating >= 0) {
        row.album_rating = static_cast<unsigned>(snapshot.facts.album_rating);
    }
    // The file as it was read, for the row to follow it by.
    row.source_revision = snapshot.revision;
    row.probed = true;
    return row;
}

} // namespace trackknife::bench
