// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/identify_session.hpp"

#include "trackknife/musicbrainz/acoustid.hpp"
#include "trackknife/musicbrainz/discogs.hpp"
#include "trackknife/musicbrainz/web_service.hpp"
#include "uicommon/track_grouping.hpp"

#include <QCollator>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QLocale>
#include <QRegularExpression>
#include <QStringList>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <iterator>
#include <ranges>
#include <utility>

namespace trackknife::bench {

namespace {

// What a file's name says its title is -- without its extension,
// and without a leading track number: "01-Aden.flac", "1. Aden", "01 - Aden".
[[nodiscard]] QString titleFromName(const QString& path) {
    auto name = QFileInfo{path}.completeBaseName();
    static const QRegularExpression number{QStringLiteral(R"(^\s*\d{1,3}\s*[-._)]?\s*)")};
    name.remove(number);
    return name.trimmed();
}

[[nodiscard]] QString text(const std::string& value) { return QString::fromUtf8(value); }

[[nodiscard]] QString duration(const std::optional<std::int64_t> milliseconds) {
    return milliseconds && *milliseconds >= 0 ? ui::formatTrackMinutes(*milliseconds)
                                              : QStringLiteral("—");
}

[[nodiscard]] QString version_text(const musicbrainz::Release& release) {
    QStringList parts;
    for (const auto& part : {release.date, release.country, release.disambiguation, release.label,
                             release.catalog_number}) {
        if (!part.empty()) {
            parts.push_back(text(part));
        }
    }
    return parts.join(QStringLiteral(" · "));
}

[[nodiscard]] QString media_text(const musicbrainz::Release& release) {
    QStringList formats;
    for (const auto& medium : release.media) {
        if (!medium.format.empty()) {
            formats.push_back(text(medium.format));
        }
    }
    formats.removeDuplicates();
    auto result = formats.join(QStringLiteral(" + "));
    if (release.media.size() > 1U) {
        result += QStringLiteral(" × %1").arg(release.media.size());
    }
    return result;
}

[[nodiscard]] QString credit_text(const std::vector<musicbrainz::ArtistCredit>& credits) {
    std::string joined;
    for (const auto& credit : credits) {
        joined += credit.name;
        joined += credit.join_phrase;
    }
    return text(joined);
}

} // namespace

// Matching.

TrackMatchSession::TrackMatchSession(musicbrainz::Release release,
                                     std::vector<musicbrainz::LocalTrackDescriptor> local_tracks,
                                     std::vector<QString> local_paths,
                                     std::vector<std::size_t> item_indexes, QObject* parent,
                                     std::vector<QString> other_albums)
    : QObject(parent), release_(std::move(release)), local_tracks_(std::move(local_tracks)),
      local_paths_(std::move(local_paths)), item_indexes_(std::move(item_indexes)),
      other_albums_(std::move(other_albums)),
      own_count_(local_tracks_.size() - std::min(other_albums_.size(), local_tracks_.size())),
      status_(tr("Preparing suggested matches…")) {
    std::size_t release_track_count = 0;
    for (const auto& medium : release_.media) {
        release_track_count += medium.tracks.size();
    }
    if (local_tracks_.size() > 2'000U || release_track_count > 2'000U ||
        local_tracks_.size() != item_indexes_.size()) {
        status_ = tr("Track matching supports up to 2,000 local files and 2,000 release "
                     "tracks. Choose a smaller selection.");
        return;
    }
    // Keep the potentially expensive similarity matcher off the UI thread.
    auto* watcher = new QFutureWatcher<musicbrainz::ReleaseAlignment>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        alignment_ = watcher->result();
        watcher->deleteLater();
        // Those offered were not aligned: unplaced, until the person
        // places one.
        for (auto local = own_count_; local < local_tracks_.size(); ++local) {
            alignment_.tracks.push_back(musicbrainz::TrackAlignment{.local_index = local,
                                                                    .release_track_index = {},
                                                                    .confidence = 0.0,
                                                                    .user_confirmed = false});
        }
        const auto track_count = alignment_.release_tracks.size();
        slots_.resize(track_count);
        // A track another album of this Identify has is left to
        // it; a file aligned to one goes to one of the same title not taken.
        const auto avoided = [this, track_count](const std::size_t index) {
            if (index >= track_count) {
                return false;
            }
            const auto& track = alignment_.release_tracks[index];
            return avoid_.contains(TrackKey{track.medium_position, track.track.position});
        };
        const auto title = [this](const std::size_t index) {
            return text(alignment_.release_tracks[index].track.title).simplified().toCaseFolded();
        };
        std::vector<bool> placed(local_tracks_.size(), false);
        for (std::size_t local = 0; local < own_count_; ++local) {
            const auto& match = alignment_.tracks[local];
            if (match.confidence < 0.5 || !match.release_track_index ||
                *match.release_track_index >= track_count) {
                continue;
            }
            auto target = *match.release_track_index;
            if (avoided(target)) {
                std::optional<std::size_t> other;
                for (std::size_t index = 0; index < track_count && !other; ++index) {
                    if (index != target && !avoided(index) && !slots_[index] &&
                        title(index) == title(target)) {
                        other = index;
                    }
                }
                if (!other) {
                    continue;
                }
                target = *other;
            }
            if (!slots_[target]) {
                slots_[target] = local;
                placed[local] = true;
            }
        }
        // Fill remaining gaps in file order as reviewable proposals, not
        // confidence claims -- those no other album has first.
        for (const bool any : {false, true}) {
            std::size_t gap = 0;
            for (std::size_t local = 0; local < own_count_; ++local) {
                if (placed[local]) {
                    continue;
                }
                while (gap < slots_.size() && (slots_[gap] || (!any && avoided(gap)))) {
                    ++gap;
                }
                if (gap >= track_count && !any) {
                    break;
                }
                if (gap == slots_.size()) {
                    slots_.push_back(local);
                } else {
                    slots_[gap] = local;
                }
                placed[local] = true;
            }
        }
        for (auto local = own_count_; local < local_tracks_.size(); ++local) {
            slots_.push_back(local);
        }
        ready_ = true;
        refresh();
    });
    // Only the album's own files are aligned: one offered never takes a
    // track from them.
    std::vector own(local_tracks_.begin(),
                    local_tracks_.begin() + static_cast<std::ptrdiff_t>(own_count_));
    watcher->setFuture(QtConcurrent::run(
        [release = release_, tracks = std::move(own), token = cancellation_.token()] {
            return musicbrainz::align_release_tracks(tracks, release, token);
        }));
}

TrackMatchSession::~TrackMatchSession() { cancellation_.request_cancellation(); }

QString TrackMatchSession::fitSummary() const {
    if (!ready_) {
        return {};
    }
    std::size_t good = 0;
    std::size_t doubtful = 0;
    std::size_t poor = 0;
    for (const auto& row : rows_) {
        if (!row.fit) {
            continue;
        }
        switch (*row.fit) {
        case musicbrainz::PairFit::good:
            ++good;
            break;
        case musicbrainz::PairFit::doubtful:
            ++doubtful;
            break;
        case musicbrainz::PairFit::poor:
            ++poor;
            break;
        }
    }
    if (good + doubtful + poor == 0U) {
        return {};
    }
    if (doubtful + poor == 0U) {
        return good == 1U ? tr("It fits") : tr("All %1 fit").arg(good);
    }
    QStringList parts;
    if (good > 0U) {
        parts << tr("%1 fit").arg(good);
    }
    if (doubtful > 0U) {
        parts << tr("%1 worth a look").arg(doubtful);
    }
    if (poor > 0U) {
        parts << tr("%1 likely wrong").arg(poor);
    }
    return parts.join(QStringLiteral(" · "));
}

QString TrackMatchSession::heading() const {
    QStringList named{text(release_.title)};
    for (const auto& part : {release_.date, release_.country}) {
        if (!part.empty()) {
            named << text(part);
        }
    }
    return tr("Match files to %1").arg(named.join(QStringLiteral(" · ")));
}

QString TrackMatchSession::localPath(const std::size_t local) const {
    if (local < local_paths_.size() && !local_paths_[local].isEmpty()) {
        return local_paths_[local];
    }
    return local_tracks_[local].title.empty() ? tr("File %1").arg(local + 1)
                                              : text(local_tracks_[local].title);
}

QString TrackMatchSession::trackLabel(const std::size_t target) const {
    const auto& track = alignment_.release_tracks[target];
    return tr("%1.%2 · %3")
        .arg(track.medium_position)
        .arg(track.track.position)
        .arg(text(track.track.title));
}

bool TrackMatchSession::canMoveUp(const int row) const { return ready_ && row > 0; }

bool TrackMatchSession::canMoveDown(const int row) const {
    return ready_ && row >= 0 && static_cast<std::size_t>(row) + 1 < slots_.size();
}

bool TrackMatchSession::canUnmatch(const int row) const {
    return ready_ && row >= 0 && static_cast<std::size_t>(row) < alignment_.release_tracks.size() &&
           static_cast<std::size_t>(row) < slots_.size() &&
           slots_[static_cast<std::size_t>(row)].has_value();
}

bool TrackMatchSession::canStage() const {
    return ready_ &&
           std::ranges::any_of(assignments_, [](const auto& value) { return value.has_value(); });
}

bool TrackMatchSession::isGap(const std::size_t row) const {
    return ready_ && row < alignment_.release_tracks.size() && row < slots_.size() &&
           !slots_[row].has_value();
}

void TrackMatchSession::fillGap(const std::size_t from, const std::size_t gap) {
    if (!isGap(gap) || from >= slots_.size() || !slots_[from]) {
        return;
    }
    slots_[gap] = slots_[from];
    if (from < alignment_.release_tracks.size()) {
        slots_[from].reset();
    } else {
        slots_.erase(slots_.begin() + static_cast<std::ptrdiff_t>(from));
    }
    refresh(gap);
}

void TrackMatchSession::placeOn(const std::size_t from, const std::size_t track) {
    if (!ready_ || from >= slots_.size() || !slots_[from] || from == track ||
        track >= alignment_.release_tracks.size()) {
        return;
    }
    if (isGap(track)) {
        fillGap(from, track);
        return;
    }
    std::swap(slots_[from], slots_[track]);
    refresh(track);
}

void TrackMatchSession::moveDisc(const std::size_t from, const std::size_t to) {
    if (!ready_ || from == to) {
        return;
    }
    std::vector<std::size_t> taken;
    std::vector<std::size_t> given;
    for (std::size_t index = 0; index < alignment_.release_tracks.size(); ++index) {
        const auto disc = alignment_.release_tracks[index].medium_position;
        if (disc == from) {
            taken.push_back(index);
        } else if (disc == to) {
            given.push_back(index);
        }
    }
    const auto count = std::min(taken.size(), given.size());
    if (count == 0U) {
        return;
    }
    for (std::size_t at = 0; at < count; ++at) {
        std::swap(slots_[taken[at]], slots_[given[at]]);
    }
    refresh(given.front());
}

std::vector<std::size_t> TrackMatchSession::discsWithFiles() const {
    std::vector<std::size_t> discs;
    for (std::size_t index = 0; index < alignment_.release_tracks.size() && index < slots_.size();
         ++index) {
        const auto disc = alignment_.release_tracks[index].medium_position;
        if (slots_[index] && *slots_[index] < own_count_ &&
            std::ranges::find(discs, disc) == discs.end()) {
            discs.push_back(disc);
        }
    }
    return discs;
}

std::size_t TrackMatchSession::discTrackCount(const std::size_t disc) const {
    return static_cast<std::size_t>(
        std::ranges::count_if(alignment_.release_tracks,
                              [disc](const auto& track) { return track.medium_position == disc; }));
}

std::set<TrackMatchSession::TrackKey> TrackMatchSession::pairedTracks() const {
    std::set<TrackKey> paired;
    for (std::size_t index = 0; index < alignment_.release_tracks.size() && index < slots_.size();
         ++index) {
        if (slots_[index] && *slots_[index] < own_count_) {
            const auto& track = alignment_.release_tracks[index];
            paired.insert(TrackKey{track.medium_position, track.track.position});
        }
    }
    return paired;
}

void TrackMatchSession::move(const int row, const int direction) {
    if (!ready_ || row < 0 || (direction < 0 && row == 0) ||
        (direction > 0 && static_cast<std::size_t>(row) + 1 >= slots_.size())) {
        return;
    }
    const auto at = static_cast<std::size_t>(row);
    const auto target = direction < 0 ? at - 1 : at + 1;
    std::swap(slots_[at], slots_[target]);
    refresh(target);
}

void TrackMatchSession::unmatch(const int row) {
    if (!canUnmatch(row)) {
        return;
    }
    const auto at = static_cast<std::size_t>(row);
    const auto local = slots_[at];
    slots_[at].reset();
    slots_.push_back(local);
    refresh(slots_.size() - 1);
}

void TrackMatchSession::resetOrder(const bool by_filename) {
    if (!ready_) {
        return;
    }
    std::vector<std::size_t> files;
    files.reserve(own_count_);
    for (std::size_t local = 0; local < own_count_; ++local) {
        files.push_back(local);
    }
    if (by_filename) {
        QCollator collator;
        if (collator.locale().language() == QLocale::C) {
            collator.setLocale(QLocale{QLocale::English});
        }
        collator.setNumericMode(true);
        collator.setCaseSensitivity(Qt::CaseInsensitive);
        std::stable_sort(files.begin(), files.end(), [this, &collator](auto a, auto b) {
            return collator.compare(QFileInfo(localPath(a)).fileName(),
                                    QFileInfo(localPath(b)).fileName()) < 0;
        });
    }
    slots_.assign(std::max(files.size(), alignment_.release_tracks.size()), std::nullopt);
    for (std::size_t row = 0; row < files.size(); ++row) {
        slots_[row] = files[row];
    }
    for (auto local = own_count_; local < local_tracks_.size(); ++local) {
        slots_.push_back(local);
    }
    refresh(0);
}

void TrackMatchSession::refresh(const std::optional<std::size_t> selected) {
    while (slots_.size() > alignment_.release_tracks.size() && !slots_.back()) {
        slots_.pop_back();
    }
    assignments_.assign(local_tracks_.size(), std::nullopt);
    rows_.clear();
    rows_.reserve(slots_.size());
    std::size_t count = 0;
    std::size_t taken = 0;
    for (std::size_t row = 0; row < slots_.size(); ++row) {
        Row entry;
        if (const auto local = slots_[row]) {
            entry.file = QFileInfo(localPath(*local)).fileName();
            entry.file_tool_tip = localPath(*local);
            entry.length = duration(local_tracks_[*local].duration_ms);
            if (row < alignment_.release_tracks.size()) {
                assignments_[*local] = row;
                const auto& track = alignment_.release_tracks[row];
                entry.pairing = tr("→ %1.%2").arg(track.medium_position).arg(track.track.position);
                entry.pairing_tool_tip =
                    tr("Paired with %1. Review before staging.").arg(trackLabel(row));
                entry.paired = true;
                if (*local >= own_count_) {
                    ++taken;
                    entry.pairing_tool_tip +=
                        tr(" Taken from %1.").arg(other_albums_[*local - own_count_]);
                } else {
                    ++count;
                }
            }
        } else {
            entry.file = tr("No local file");
            entry.pairing = tr("— Gap");
            entry.gap = true;
        }
        if (row < alignment_.release_tracks.size()) {
            const auto& track = alignment_.release_tracks[row];
            entry.track = trackLabel(row);
            entry.track_length = duration(track.track.length_ms);
            entry.disc = track.medium_position;
            entry.number = track.track.position;
            entry.title = text(track.track.title);
            QStringList heading{tr("Disc %1").arg(track.medium_position)};
            for (const auto& part : {track.medium_format, track.medium_title}) {
                if (!part.empty()) {
                    heading << text(part);
                }
            }
            entry.disc_heading = heading.join(QStringLiteral(" · "));
            if (const auto local = slots_[row];
                local && track.track.length_ms && local_tracks_[*local].duration_ms) {
                const auto delta = *local_tracks_[*local].duration_ms - *track.track.length_ms;
                entry.delta_seconds = static_cast<int>((delta + (delta < 0 ? -500 : 500)) / 1000);
                entry.doubtful = delta > 3'000 || delta < -3'000;
            }
            if (const auto local = slots_[row]) {
                // Untagged, a file's name says its title.
                auto described = local_tracks_[*local];
                if (described.title.empty()) {
                    described.title = titleFromName(localPath(*local)).toStdString();
                }
                entry.fit = musicbrainz::pair_fit(described, track.track);
                entry.doubtful = entry.doubtful || *entry.fit != musicbrainz::PairFit::good;
            }
        } else if (const auto local = slots_[row]; local && *local >= own_count_) {
            const auto& album = other_albums_[*local - own_count_];
            entry.other = true;
            entry.pairing = tr("Other album");
            entry.pairing_tool_tip =
                tr("In %1. Drop it on a track to move it to this album.").arg(album);
            entry.track = tr("— Stays in %1").arg(album);
        } else {
            entry.pairing = tr("Unmatched");
            entry.track = tr("— No tags will be staged");
        }
        rows_.push_back(std::move(entry));
    }
    status_ = tr("%1 files paired · %2 files unmatched · %3 album tracks without a file. "
                 "Pairings are suggestions until you Stage matches.")
                  .arg(count + taken)
                  .arg(own_count_ - count)
                  .arg(alignment_.release_tracks.size() - count - taken);
    if (taken > 0U) {
        status_ += tr(" %n taken from other albums.", nullptr, static_cast<int>(taken));
    }
    emit changed(selected && !slots_.empty()
                     ? static_cast<int>(std::min(*selected, slots_.size() - 1))
                     : -1);
}

void TrackMatchSession::stage() {
    if (!canStage()) {
        return;
    }
    auto confirmed = musicbrainz::confirm_release_mapping(alignment_, assignments_);
    if (!confirmed) {
        status_ = text(confirmed.error().message);
        emit changed(-1);
        return;
    }
    auto proposals = musicbrainz::release_metadata_proposals(release_, *confirmed, item_indexes_);
    if (!proposals) {
        status_ = text(proposals.error().message);
        emit changed(-1);
        return;
    }
    emit accepted(std::move(*proposals));
}

// Identifying.

IdentifySession::IdentifySession(MusicBrainzLookupService service,
                                 std::vector<musicbrainz::LocalTrackDescriptor> local_tracks,
                                 std::vector<QString> local_paths,
                                 std::vector<std::size_t> item_indexes, QString initial_artist,
                                 QString initial_release, QString tagged_release, QObject* parent)
    : QObject(parent), service_(std::move(service)), local_tracks_(std::move(local_tracks)),
      local_paths_(std::move(local_paths)), item_indexes_(std::move(item_indexes)),
      initial_artist_(std::move(initial_artist)), initial_release_(std::move(initial_release)),
      tagged_release_(std::move(tagged_release)),
      status_(QStringLiteral("Searches MusicBrainz by text — no MusicBrainz tags are needed")) {}

IdentifySession::~IdentifySession() = default;

bool IdentifySession::canScan() const {
    return !busy_ && static_cast<bool>(service_.fingerprint) &&
           static_cast<bool>(service_.acoustid_lookup) && !local_paths_.empty();
}

void IdentifySession::setBusy(const bool busy) {
    busy_ = busy;
    emit changed();
}

void IdentifySession::clearFound() {
    dropMatch();
    rows_.clear();
    row_candidates_.clear();
    candidates_.clear();
    suggested_ = -1;
    discogs_ = Discogs::none;
    ++search_;
}

// AcoustID identification: fingerprint every selected file, vote
// releases by how many files matched a recording on them, then load the top
// candidates into the same version picker.
void IdentifySession::scan() {
    if (!canScan()) {
        return;
    }
    clearFound();
    scan_votes_.clear();
    scan_matched_files_ = 0U;
    setBusy(true);
    scanFile(0U);
}

void IdentifySession::scanFile(const std::size_t position) {
    if (position >= local_paths_.size()) {
        finishScan();
        return;
    }
    status_ =
        QStringLiteral("Fingerprinting file %1 of %2…").arg(position + 1U).arg(local_paths_.size());
    emit changed();
    const QPointer self{this};
    service_.fingerprint(local_paths_[position], [self, position](core::Result<AcoustIdFingerprint>
                                                                      fingerprint) {
        if (self.isNull()) {
            return;
        }
        if (!fingerprint) {
            self->status_ =
                QStringLiteral("Fingerprinting failed · %1").arg(text(fingerprint.error().message));
            self->setBusy(false);
            return;
        }
        self->status_ = QStringLiteral("Looking up file %1 of %2…")
                            .arg(position + 1U)
                            .arg(self->local_paths_.size());
        emit self->changed();
        self->service_.acoustid_lookup(*fingerprint, [self,
                                                      position](core::Result<QByteArray> body) {
            if (self.isNull()) {
                return;
            }
            if (!body) {
                self->status_ =
                    QStringLiteral("AcoustID lookup failed · %1").arg(text(body.error().message));
                self->setBusy(false);
                return;
            }
            const auto lookup = musicbrainz::parse_acoustid_lookup(
                std::string_view{body->constData(), static_cast<std::size_t>(body->size())});
            if (!lookup) {
                self->status_ =
                    QStringLiteral("AcoustID lookup failed · %1").arg(text(lookup.error().message));
                self->setBusy(false);
                return;
            }
            auto matched = false;
            for (const auto& result : lookup->results) {
                if (result.score < 0.5) {
                    continue;
                }
                for (const auto& recording : result.recordings) {
                    for (const auto& release_id : recording.release_ids) {
                        self->scan_votes_[release_id].insert(position);
                        matched = true;
                    }
                }
            }
            if (matched) {
                ++self->scan_matched_files_;
            }
            self->scanFile(position + 1U);
        });
    });
}

void IdentifySession::finishScan() {
    if (scan_votes_.empty()) {
        status_ = QStringLiteral(
            "No AcoustID matches — try the text search, or the files may be unsubmitted");
        setBusy(false);
        return;
    }
    std::vector<std::pair<std::string, std::size_t>> ranked;
    ranked.reserve(scan_votes_.size());
    for (const auto& [release_id, files] : scan_votes_) {
        ranked.emplace_back(release_id, files.size());
    }
    std::ranges::stable_sort(
        ranked, [](const auto& left, const auto& right) { return left.second > right.second; });
    constexpr std::size_t maximum_candidates = 5U;
    if (ranked.size() > maximum_candidates) {
        ranked.resize(maximum_candidates);
    }
    scan_candidates_ = std::move(ranked);
    loadScanCandidate(0U);
}

void IdentifySession::loadScanCandidate(const std::size_t rank) {
    if (rank >= scan_candidates_.size()) {
        if (candidates_.empty()) {
            status_ = QStringLiteral("No AcoustID candidate could be loaded");
        } else {
            status_ =
                QStringLiteral(
                    "%1 fingerprint %2 · matched %3 of %4 files · every version is its own row")
                    .arg(candidates_.size())
                    .arg(candidates_.size() == 1U ? QStringLiteral("candidate")
                                                  : QStringLiteral("candidates"))
                    .arg(scan_matched_files_)
                    .arg(local_paths_.size());
            suggested_ = 0;
        }
        setBusy(false);
        return;
    }
    status_ =
        QStringLiteral("Loading candidate %1 of %2…").arg(rank + 1U).arg(scan_candidates_.size());
    emit changed();
    const auto url = musicbrainz::build_release_lookup_url(scan_candidates_[rank].first);
    if (!url) {
        loadScanCandidate(rank + 1U);
        return;
    }
    const QPointer self{this};
    service_.fetch(QString::fromStdString(*url), [self, rank](core::Result<QByteArray> body) {
        if (self.isNull()) {
            return;
        }
        if (body) {
            auto release = musicbrainz::parse_release_lookup(
                std::string_view{body->constData(), static_cast<std::size_t>(body->size())});
            if (release) {
                const auto matched = self->scan_candidates_[rank].second;
                self->row_candidates_.push_back(self->candidates_.size());
                self->rows_.push_back(Candidate{
                    .match =
                        QStringLiteral("%1/%2 files").arg(matched).arg(self->local_paths_.size()),
                    .match_tool_tip = {},
                    .album = text(release->title),
                    .album_tool_tip = text(release->id),
                    .artist = credit_text(release->artist_credits),
                    .tracks = QString::number(release->track_count),
                    .media = media_text(*release),
                    .version = version_text(*release),
                });
                self->candidates_.push_back(std::move(*release));
            }
        }
        self->loadScanCandidate(rank + 1U);
    });
}

void IdentifySession::start() {
    if (const auto id = musicbrainz::release_id_in(tagged_release_.toStdString())) {
        lookUp(musicbrainz::ReleaseSource::musicbrainz, *id, true);
    } else if (const auto discogs =
                   musicbrainz::discogs_release_id_in(tagged_release_.toStdString());
               discogs && service_.discogs) {
        lookUp(musicbrainz::ReleaseSource::discogs, *discogs, true);
    }
}

void IdentifySession::search(const QString& artist, const QString& release) {
    if (busy_ || !service_.fetch) {
        return;
    }
    // A link or id pasted in either field: that release -- or that
    // album's versions -- not a search.
    for (const auto* named : {&release, &artist}) {
        const auto text = named->toStdString();
        if (const auto id = musicbrainz::release_id_in(text)) {
            lookUp(musicbrainz::ReleaseSource::musicbrainz, *id, false);
            return;
        }
        if (const auto group = musicbrainz::release_group_id_in(text)) {
            lookUpGroup(musicbrainz::ReleaseSource::musicbrainz, *group, Named::group);
            return;
        }
        // Discogs' too, where there is a token to ask it with.
        const auto discogs_release = musicbrainz::discogs_release_id_in(text);
        const auto discogs_master = musicbrainz::discogs_master_id_in(text);
        if ((discogs_release || discogs_master) && !service_.discogs) {
            status_ = QStringLiteral("Set a Discogs token in Settings → Metadata services to "
                                     "look up Discogs releases");
            emit changed();
            return;
        }
        if (discogs_release) {
            lookUp(musicbrainz::ReleaseSource::discogs, *discogs_release, false);
            return;
        }
        if (discogs_master) {
            lookUpGroup(musicbrainz::ReleaseSource::discogs, *discogs_master, Named::group);
            return;
        }
    }
    const auto url = musicbrainz::build_release_search_url(musicbrainz::ReleaseSearchQuery{
        .artist = artist.trimmed().toStdString(),
        .release = release.trimmed().toStdString(),
        .track_count = std::nullopt,
        .limit = 25U,
    });
    if (!url) {
        status_ = QStringLiteral("Enter an artist or an album to search");
        emit changed();
        return;
    }
    searched_artist_ = artist.trimmed();
    searched_release_ = release.trimmed();
    musicbrainz_failure_.clear();
    discogs_failure_.clear();
    status_ = QStringLiteral("Searching MusicBrainz…");
    clearFound();
    setBusy(true);
    const QPointer self{this};
    service_.fetch(QString::fromStdString(*url), [self](core::Result<QByteArray> body) {
        if (!self.isNull()) {
            self->finishSearch(std::move(body));
        }
    });
}

void IdentifySession::finishSearch(core::Result<QByteArray> body) {
    auto parsed =
        body ? musicbrainz::parse_release_search(
                   std::string_view{body->constData(), static_cast<std::size_t>(body->size())})
             : core::Result<musicbrainz::ReleaseSearchResult>{std::unexpected(body.error())};
    if (parsed) {
        const auto ranked = musicbrainz::rank_release_candidates(local_tracks_, *parsed);
        candidates_ = std::move(parsed->releases);
        for (const auto& entry : ranked) {
            const auto& release = candidates_[entry.release_index];
            row_candidates_.push_back(entry.release_index);
            rows_.push_back(Candidate{
                .match = release.track_count == local_tracks_.size()
                             ? QStringLiteral("Same track count")
                             : QStringLiteral("Different track count"),
                .match_tool_tip = QStringLiteral("Search relevance: %1/100 · ranking score: %2")
                                      .arg(release.search_score)
                                      .arg(entry.score),
                .album = text(release.title),
                .album_tool_tip = text(release.id),
                .artist = credit_text(release.artist_credits),
                .tracks = QString::number(release.track_count),
                .media = media_text(release),
                .version = version_text(release),
            });
        }
    } else {
        musicbrainz_failure_ = text(parsed.error().message);
    }
    if (service_.discogs) {
        discogs_ = Discogs::waiting;
    }
    busy_ = false;
    sayFound();
    emit changed();
}

void IdentifySession::askDiscogs() {
    if (discogs_ == Discogs::waiting) {
        discogs_ = Discogs::asking;
        searchDiscogs(false);
    }
}

void IdentifySession::searchDiscogs(const bool by_title) {
    const auto url = musicbrainz::build_discogs_search_url(musicbrainz::ReleaseSearchQuery{
        .artist = by_title ? std::string{} : searched_artist_.toStdString(),
        .release = searched_release_.toStdString(),
        .track_count = std::nullopt,
        .limit = musicbrainz::discogs_search_page,
    });
    if (!url) {
        finishDiscogsSearch(std::unexpected(url.error()), by_title);
        return;
    }
    const QPointer self{this};
    service_.fetch(QString::fromStdString(*url),
                   [self, by_title, search = search_](core::Result<QByteArray> body) {
                       // Searched for something else meanwhile: not of it.
                       if (!self.isNull() && self->search_ == search) {
                           self->finishDiscogsSearch(std::move(body), by_title);
                       }
                   });
}

void IdentifySession::finishDiscogsSearch(core::Result<QByteArray> body, const bool by_title) {
    auto parsed =
        body ? musicbrainz::parse_discogs_search(
                   std::string_view{body->constData(), static_cast<std::size_t>(body->size())},
                   musicbrainz::WebServiceLimits{.releases = musicbrainz::discogs_search_page})
             : core::Result<musicbrainz::ReleaseSearchResult>{std::unexpected(body.error())};
    if (parsed) {
        // The artist searched for, where Discogs has them, rather than
        // others whose names hold the word; CDs and digital releases only:
        // what files are tagged from.
        musicbrainz::keep_artist(*parsed, searched_artist_.toStdString(), by_title);
        musicbrainz::keep_cd_and_digital(*parsed, musicbrainz::discogs_search_limit);
        // Nothing by artist and album: asked again by the album alone, the
        // artist's kept -- Discogs may know them by another name.
        if (parsed->releases.empty() && !by_title && !searched_artist_.isEmpty() &&
            !searched_release_.isEmpty()) {
            searchDiscogs(true);
            return;
        }
        // In Discogs' own order, after MusicBrainz's: its search says no
        // track counts to rank by.
        for (auto& release : parsed->releases) {
            row_candidates_.push_back(candidates_.size());
            rows_.push_back(Candidate{
                .match = QStringLiteral("Discogs"),
                .match_tool_tip = QStringLiteral("Found on Discogs, in Discogs' order · its "
                                                 "tracks are known once it is previewed"),
                .album = text(release.title),
                .album_tool_tip = QStringLiteral("Discogs release %1").arg(text(release.id)),
                .artist = credit_text(release.artist_credits),
                .tracks = {},
                .media = media_text(release),
                .version = version_text(release),
            });
            candidates_.push_back(std::move(release));
        }
    } else {
        discogs_failure_ = text(parsed.error().message);
    }
    discogs_ = Discogs::none;
    sayFound();
    emit changed();
}

void IdentifySession::sayFound() {
    const auto discogs = static_cast<std::size_t>(
        std::ranges::count_if(candidates_, [](const musicbrainz::Release& release) {
            return release.source == musicbrainz::ReleaseSource::discogs;
        }));
    QStringList failures;
    if (!musicbrainz_failure_.isEmpty()) {
        failures.push_back(QStringLiteral("MusicBrainz: %1").arg(musicbrainz_failure_));
    }
    if (!discogs_failure_.isEmpty()) {
        failures.push_back(QStringLiteral("Discogs: %1").arg(discogs_failure_));
    }
    if (discogs_ != Discogs::none) {
        failures.push_back(QStringLiteral("searching Discogs…"));
    }
    const auto rest = failures.join(QStringLiteral(" · "));
    // Said once the version loading has come.
    auto& said = busy_ ? listed_status_ : status_;
    if (candidates_.empty()) {
        said = rest.isEmpty() ? QStringLiteral("No releases found — adjust the search text")
               : discogs_ != Discogs::none ? QStringLiteral("Nothing found yet · %1").arg(rest)
                                           : QStringLiteral("Search failed · %1").arg(rest);
        return;
    }
    said =
        QStringLiteral("%1 release %2%3 · every version of an album is its own row%4")
            .arg(candidates_.size())
            .arg(candidates_.size() == 1U ? QStringLiteral("version") : QStringLiteral("versions"))
            .arg(discogs == 0U ? QString{} : QStringLiteral(" · %1 from Discogs").arg(discogs))
            .arg(rest.isEmpty() ? QString{} : QStringLiteral(" · ") + rest);
    suggested_ = 0;
}

void IdentifySession::lookUp(const musicbrainz::ReleaseSource source, const std::string& release_id,
                             const bool tagged) {
    if (busy_ || !service_.fetch) {
        return;
    }
    const auto url = source == musicbrainz::ReleaseSource::discogs
                         ? musicbrainz::build_discogs_release_url(release_id)
                         : musicbrainz::build_release_lookup_url(release_id);
    if (!url) {
        return;
    }
    status_ = QStringLiteral("Looking up the release…");
    clearFound();
    setBusy(true);
    const QPointer self{this};
    service_.fetch(QString::fromStdString(*url),
                   [self, source, tagged](core::Result<QByteArray> body) {
                       if (!self.isNull()) {
                           self->finishReleaseLookup(source, std::move(body), tagged);
                       }
                   });
}

void IdentifySession::finishReleaseLookup(const musicbrainz::ReleaseSource source,
                                          core::Result<QByteArray> body, const bool tagged) {
    const auto discogs = source == musicbrainz::ReleaseSource::discogs;
    auto release = core::Result<musicbrainz::Release>{std::unexpected(core::Error{})};
    if (!body) {
        release = std::unexpected(std::move(body.error()));
    } else {
        const std::string_view answer{body->constData(), static_cast<std::size_t>(body->size())};
        release = discogs ? musicbrainz::parse_discogs_release(answer)
                          : musicbrainz::parse_release_lookup(answer);
    }
    if (!release) {
        status_ = tagged ? QStringLiteral("The release the files are tagged with could not be "
                                          "looked up · %1 — search for it instead")
                               .arg(text(release.error().message))
                         : QStringLiteral("The release could not be looked up · %1")
                               .arg(text(release.error().message));
        setBusy(false);
        return;
    }
    row_candidates_.push_back(0U);
    rows_.push_back(Candidate{
        .match = (tagged ? QStringLiteral("Tagged release") : QStringLiteral("Release named")) +
                 (discogs ? QStringLiteral(" · Discogs") : QString{}),
        .match_tool_tip = release->track_count == local_tracks_.size()
                              ? QStringLiteral("Same track count")
                              : QStringLiteral("Different track count"),
        .album = text(release->title),
        .album_tool_tip = discogs ? QStringLiteral("Discogs release %1").arg(text(release->id))
                                  : text(release->id),
        .artist = credit_text(release->artist_credits),
        .tracks = QString::number(release->track_count),
        .media = media_text(*release),
        .version = version_text(*release),
    });
    const auto group = release->release_group_id;
    candidates_.push_back(std::move(*release));
    suggested_ = 0;
    // A Discogs release of no master has no other versions.
    if (group.empty()) {
        status_ = tagged ? QStringLiteral("The release the files are tagged with — search to "
                                          "look for another")
                         : QStringLiteral("The release named");
        setBusy(false);
        return;
    }
    // The album's other versions beneath it, to change to.
    lookUpGroup(source, group, tagged ? Named::tagged : Named::release);
}

void IdentifySession::lookUpGroup(const musicbrainz::ReleaseSource source,
                                  const std::string& group_id, const Named named) {
    const auto url = source == musicbrainz::ReleaseSource::discogs
                         ? musicbrainz::build_discogs_master_versions_url(group_id)
                         : musicbrainz::build_release_group_releases_url(group_id);
    if (!url) {
        finishGroup(source,
                    std::unexpected(core::Error{.code = core::ErrorCode::invalid_argument,
                                                .message = "the release names no album",
                                                .context = {}}),
                    named);
        return;
    }
    if (named == Named::group) {
        status_ = QStringLiteral("Listing the album's versions…");
        clearFound();
        setBusy(true);
    } else {
        status_ = QStringLiteral("Listing the album's other versions…");
        emit changed();
    }
    const QPointer self{this};
    service_.fetch(QString::fromStdString(*url),
                   [self, source, named](core::Result<QByteArray> body) {
                       if (!self.isNull()) {
                           self->finishGroup(source, std::move(body), named);
                       }
                   });
}

void IdentifySession::finishGroup(const musicbrainz::ReleaseSource source,
                                  core::Result<QByteArray> body, const Named named) {
    const auto discogs = source == musicbrainz::ReleaseSource::discogs;
    const auto limit = discogs ? musicbrainz::discogs_master_versions_limit
                               : musicbrainz::release_group_releases_limit;
    auto listed = core::Result<musicbrainz::ReleaseSearchResult>{std::unexpected(core::Error{})};
    if (!body) {
        listed = std::unexpected(std::move(body.error()));
    } else {
        const std::string_view answer{body->constData(), static_cast<std::size_t>(body->size())};
        const musicbrainz::WebServiceLimits limits{.releases = limit};
        listed = discogs ? musicbrainz::parse_discogs_master_versions(answer, limits)
                         : musicbrainz::parse_release_search(answer, limits);
        // A master's CD and digital versions only.
        if (listed && discogs) {
            musicbrainz::keep_cd_and_digital(*listed, limit);
        }
    }
    const auto first = named == Named::tagged
                           ? QStringLiteral("The release the files are tagged with")
                           : QStringLiteral("The release named");
    if (!listed) {
        status_ = named == Named::group
                      ? QStringLiteral("The album's versions could not be listed · %1")
                            .arg(text(listed.error().message))
                      : QStringLiteral("%1 · its album's other versions could not be listed · %2")
                            .arg(first, text(listed.error().message));
        setBusy(false);
        return;
    }
    // Those with as many tracks as files first, then by date.
    auto& releases = listed->releases;
    std::erase_if(releases, [this](const musicbrainz::Release& release) {
        return std::ranges::any_of(
            candidates_, [&release](const auto& candidate) { return candidate.id == release.id; });
    });
    std::ranges::stable_sort(releases, [this](const auto& left, const auto& right) {
        const auto left_fits = left.track_count == local_tracks_.size();
        const auto right_fits = right.track_count == local_tracks_.size();
        if (left_fits != right_fits) {
            return left_fits;
        }
        return (left.date.empty() ? std::string{"9999"} : left.date) <
               (right.date.empty() ? std::string{"9999"} : right.date);
    });
    const auto others = releases.size();
    for (auto& release : releases) {
        // A Discogs master lists its versions without their artists: the
        // release named's.
        if (release.artist_credits.empty() && !candidates_.empty()) {
            release.artist_credits = candidates_.front().artist_credits;
        }
        row_candidates_.push_back(candidates_.size());
        rows_.push_back(Candidate{
            .match = (release.track_count == local_tracks_.size()
                          ? QStringLiteral("Same album · same track count")
                          : QStringLiteral("Same album")) +
                     (discogs ? QStringLiteral(" · Discogs") : QString{}),
            .match_tool_tip = QStringLiteral("Another version of the album"),
            .album = text(release.title),
            .album_tool_tip = discogs ? QStringLiteral("Discogs release %1").arg(text(release.id))
                                      : text(release.id),
            .artist = credit_text(release.artist_credits),
            .tracks = release.track_count == 0U ? QString{} : QString::number(release.track_count),
            .media = media_text(release),
            .version = version_text(release),
        });
        candidates_.push_back(std::move(release));
    }
    // Where there are more than one page lists.
    const auto more =
        listed->total_count > limit
            ? QStringLiteral(" · the first %1 of %2").arg(limit).arg(listed->total_count)
            : QString{};
    if (named == Named::group) {
        suggested_ = candidates_.empty() ? -1 : 0;
        status_ =
            candidates_.empty()
                ? QStringLiteral("The album has no versions on %1")
                      .arg(discogs ? QStringLiteral("Discogs") : QStringLiteral("MusicBrainz"))
                : QStringLiteral("%1 %2 of the album%3")
                      .arg(others)
                      .arg(others == 1U ? QStringLiteral("version") : QStringLiteral("versions"))
                      .arg(more);
    } else {
        status_ =
            QStringLiteral("%1, and %2 other %3 of its album%4%5")
                .arg(first)
                .arg(others)
                .arg(others == 1U ? QStringLiteral("version") : QStringLiteral("versions"))
                .arg(more, named == Named::tagged ? QStringLiteral(" — search to look for another")
                                                  : QString{});
    }
    setBusy(false);
}

void IdentifySession::use(const int row) {
    if (busy_ || row < 0 || static_cast<std::size_t>(row) >= row_candidates_.size() ||
        !service_.fetch) {
        return;
    }
    const auto index = row_candidates_[static_cast<std::size_t>(row)];
    if (index >= candidates_.size()) {
        return;
    }
    // Said again once it has come.
    if (!status_.startsWith(QStringLiteral("Loading the release"))) {
        listed_status_ = status_;
    }
    loading_row_ = row;
    // Looked up already -- tagged, or named by its id: its tracks are here.
    if (std::ranges::any_of(candidates_[index].media,
                            [](const auto& medium) { return !medium.tracks.empty(); })) {
        opened(candidates_[index]);
        return;
    }
    const auto source = candidates_[index].source;
    const auto url = source == musicbrainz::ReleaseSource::discogs
                         ? musicbrainz::build_discogs_release_url(candidates_[index].id)
                         : musicbrainz::build_release_lookup_url(candidates_[index].id);
    if (!url) {
        status_ = QStringLiteral("This candidate has no usable release id");
        emit changed();
        return;
    }
    status_ = QStringLiteral("Loading the release's track list…");
    setBusy(true);
    const QPointer self{this};
    service_.fetch(QString::fromStdString(*url), [self, source](core::Result<QByteArray> body) {
        if (!self.isNull()) {
            self->finishLookup(source, std::move(body));
        }
    });
}

void IdentifySession::finishLookup(const musicbrainz::ReleaseSource source,
                                   core::Result<QByteArray> body) {
    busy_ = false;
    if (!body) {
        opened(std::unexpected(std::move(body.error())));
        return;
    }
    const std::string_view answer{body->constData(), static_cast<std::size_t>(body->size())};
    opened(source == musicbrainz::ReleaseSource::discogs
               ? musicbrainz::parse_discogs_release(answer)
               : musicbrainz::parse_release_lookup(answer));
}

void IdentifySession::opened(core::Result<musicbrainz::Release> release) {
    // Another chosen meanwhile: that one next.
    const auto wanted = std::exchange(wanted_row_, std::nullopt);
    if (!release) {
        status_ = QStringLiteral("Loading failed · %1").arg(text(release.error().message));
        emit changed();
        if (wanted && *wanted != loading_row_) {
            use(*wanted);
        }
        return;
    }
    status_ = listed_status_;
    // The one shown before goes first, and whatever shows it.
    dropMatch();
    match_ = new TrackMatchSession(std::move(*release), local_tracks_, local_paths_, item_indexes_,
                                   this);
    matched_row_ = loading_row_;
    connect(match_, &TrackMatchSession::accepted, this, &IdentifySession::accepted);
    emit changed();
    emit matchOpened(match_);
    if (wanted && *wanted != matched_row_) {
        use(*wanted);
    }
}

void IdentifySession::preview(const int row) {
    if (row == matched_row_ && match_ != nullptr) {
        wanted_row_.reset();
        return;
    }
    if (busy_) {
        wanted_row_ = row;
        return;
    }
    use(row);
}

void IdentifySession::dropMatch() {
    wanted_row_.reset();
    matched_row_ = -1;
    if (match_ == nullptr) {
        return;
    }
    emit matchClosed();
    delete match_.data();
}

void IdentifySession::back() {
    if (match_ == nullptr) {
        return;
    }
    match_->deleteLater();
    match_ = nullptr;
    matched_row_ = -1;
    emit matchClosed();
    emit changed();
}

namespace {

// "Artist - Album - Year", as folders are named, the year anywhere or left
// out: the artist and the album of it. Any other name is the album's, whole.
void nameByFolder(TaggerSession::Identify& album, const QString& folder) {
    static const QRegularExpression bracketed{QStringLiteral(R"(\s*[(\[]\d{4}[)\]])")};
    static const QRegularExpression year{QStringLiteral(R"(^\d{4}$)")};
    auto name = folder;
    auto parts = name.remove(bracketed).split(QStringLiteral(" - "), Qt::SkipEmptyParts);
    if (parts.size() > 1) {
        parts.removeIf([](const QString& part) { return year.match(part.trimmed()).hasMatch(); });
    }
    if (parts.size() == 2 && (album.artist.isEmpty() ||
                              album.artist.compare(parts[0].trimmed(), Qt::CaseInsensitive) == 0)) {
        album.artist = parts[0].trimmed();
        album.release = parts[1].trimmed();
    } else {
        album.release = parts.size() == 1 ? parts[0].trimmed() : folder;
    }
}

// Several albums as the files of one, each a part of it. What they do not
// agree on is not said, and one without a common title goes by the folder
// they share.
[[nodiscard]] TaggerSession::Identify
joinedAlbum(const std::vector<TaggerSession::Identify>& parts) {
    const auto shared = [&parts](QString TaggerSession::Identify::* field) {
        const auto& first = parts.front().*field;
        return std::ranges::all_of(parts, [&](const auto& part) { return part.*field == first; })
                   ? first
                   : QString{};
    };
    TaggerSession::Identify joined;
    joined.artist = shared(&TaggerSession::Identify::artist);
    joined.release = shared(&TaggerSession::Identify::release);
    joined.release_id = shared(&TaggerSession::Identify::release_id);
    std::set<std::pair<std::size_t, std::size_t>> positions;
    auto repeated = false;
    for (std::size_t part = 0; part < parts.size(); ++part) {
        const auto& files = parts[part];
        std::ranges::copy(files.local_paths, std::back_inserter(joined.local_paths));
        std::ranges::copy(files.items, std::back_inserter(joined.items));
        for (auto descriptor : files.descriptors) {
            descriptor.part = part;
            if (descriptor.disc_number && descriptor.track_number) {
                repeated |=
                    !positions.emplace(*descriptor.disc_number, *descriptor.track_number).second;
            }
            joined.descriptors.push_back(std::move(descriptor));
        }
    }
    // Every CD tagged as disc 1 of itself: that is not its disc in the box.
    if (repeated) {
        for (auto& descriptor : joined.descriptors) {
            descriptor.disc_number.reset();
        }
    }
    if (joined.release.isEmpty() && !joined.local_paths.empty()) {
        auto folder = QFileInfo{joined.local_paths.front()}.path();
        for (const auto& path : joined.local_paths) {
            while (folder.size() > 1 && !path.startsWith(folder + QLatin1Char{'/'})) {
                folder = QFileInfo{folder}.path();
            }
        }
        nameByFolder(joined, QFileInfo{folder}.fileName());
    }
    return joined;
}

} // namespace

MultiIdentifySession::MultiIdentifySession(TaggerSession& tagger, MusicBrainzLookupService service,
                                           std::vector<TaggerSession::Identify> albums,
                                           QObject* parent)
    : QObject(parent), tagger_(&tagger), service_(std::move(service)) {
    albums_.reserve(albums.size());
    for (auto& files : albums) {
        albums_.push_back(albumOf(std::move(files), {}));
    }
    connect(&tagger, &TaggerSession::proposalsSettled, this, &MultiIdentifySession::settled);
    // The tagger busy -- reading the files, staging something else --
    // staging waits for it.
    connect(&tagger, &TaggerSession::changed, this, &MultiIdentifySession::stageNext);
}

MultiIdentifySession::Album
MultiIdentifySession::albumOf(TaggerSession::Identify files,
                              std::vector<TaggerSession::Identify> parts) {
    auto* session = new IdentifySession(service_, files.descriptors, files.local_paths, files.items,
                                        files.artist, files.release, files.release_id, this);
    connect(session, &IdentifySession::changed, this, [this] {
        emit changed();
        lookAhead();
    });
    // Its pairing, asked for by apply().
    connect(session, &IdentifySession::accepted, this,
            [this, session](metadata::MetadataProposalSet proposals) {
                to_stage_.emplace_back(indexOf(session), std::move(proposals));
            });
    connect(session, &IdentifySession::matchOpened, this,
            [this, session](TrackMatchSession* match) {
                // The same release as another album here --
                // a set whose discs repeat each other, split in two
                // by their tags -- pairs with the tracks that one left.
                const auto index = indexOf(session);
                std::set<TrackMatchSession::TrackKey> taken;
                for (std::size_t other = 0; other < albums_.size(); ++other) {
                    const auto* elsewhere = other == index || albums_[other].skipped
                                                ? nullptr
                                                : albums_[other].session->match();
                    if (elsewhere != nullptr && elsewhere != match &&
                        elsewhere->releaseId() == match->releaseId()) {
                        auto paired = elsewhere->pairedTracks();
                        taken.merge(paired);
                    }
                }
                match->avoid(std::move(taken));
                // Ready once paired.
                connect(match, &TrackMatchSession::changed, this, &MultiIdentifySession::changed);
                // Another version: what was said of the last one is not of it.
                albums_[index].refusal.clear();
            });
    return Album{.files = std::move(files),
                 .parts = std::move(parts),
                 .session = session,
                 .started = false,
                 .skipped = false,
                 .applied = false,
                 .staged = false,
                 .note = {},
                 .refusal = {}};
}

std::size_t MultiIdentifySession::indexOf(const IdentifySession* const session) const {
    return static_cast<std::size_t>(
        std::distance(albums_.begin(), std::ranges::find_if(albums_, [session](const Album& album) {
                          return album.session.data() == session;
                      })));
}

bool MultiIdentifySession::canJoin(const std::vector<std::size_t>& indexes) const {
    return indexes.size() > 1U && !staging() &&
           std::ranges::all_of(indexes, [this](const std::size_t index) {
               return index < albums_.size() && !albums_[index].applied;
           });
}

void MultiIdentifySession::join(std::vector<std::size_t> indexes) {
    std::ranges::sort(indexes);
    indexes.erase(std::ranges::unique(indexes).begin(), indexes.end());
    if (!canJoin(indexes)) {
        return;
    }
    std::vector<TaggerSession::Identify> parts;
    for (const auto index : indexes) {
        const auto& album = albums_[index];
        if (album.parts.empty()) {
            parts.push_back(album.files);
        } else {
            std::ranges::copy(album.parts, std::back_inserter(parts));
        }
    }
    auto files = joinedAlbum(parts);
    std::vector<Album> made;
    made.push_back(albumOf(std::move(files), std::move(parts)));
    replace(indexes, std::move(made));
}

bool MultiIdentifySession::canSplit(const std::size_t index) const {
    return index < albums_.size() && !albums_[index].parts.empty() && !albums_[index].applied &&
           !staging();
}

void MultiIdentifySession::split(const std::size_t index) {
    if (!canSplit(index)) {
        return;
    }
    std::vector<Album> made;
    for (auto& files : albums_[index].parts) {
        made.push_back(albumOf(std::move(files), {}));
    }
    replace({index}, std::move(made));
}

void MultiIdentifySession::replace(const std::vector<std::size_t>& indexes,
                                   std::vector<Album> made) {
    std::vector<IdentifySession*> gone;
    for (const auto index : std::views::reverse(indexes)) {
        auto* session = albums_[index].session.data();
        session->disconnect(this);
        gone.push_back(session);
        albums_.erase(albums_.begin() + static_cast<std::ptrdiff_t>(index));
    }
    current_ = indexes.front();
    albums_.insert(albums_.begin() + static_cast<std::ptrdiff_t>(current_),
                   std::make_move_iterator(made.begin()), std::make_move_iterator(made.end()));
    emit albumsChanged();
    for (auto* session : gone) {
        session->deleteLater();
    }
}

MultiIdentifySession::~MultiIdentifySession() = default;

IdentifySession* MultiIdentifySession::album(const std::size_t index) const {
    return index < albums_.size() ? albums_[index].session.data() : nullptr;
}

QString MultiIdentifySession::name(const std::size_t index) const {
    if (index >= albums_.size()) {
        return {};
    }
    const auto& files = albums_[index].files;
    if (!files.release.isEmpty()) {
        return files.artist.isEmpty() ? files.release
                                      : QStringLiteral("%1 — %2").arg(files.artist, files.release);
    }
    return files.local_paths.empty() ? QString{}
                                     : QFileInfo{files.local_paths.front()}.dir().dirName();
}

bool MultiIdentifySession::ready(const Album& album) const {
    const auto* match = album.session->match();
    return match != nullptr && match->canStage();
}

MultiIdentifySession::State MultiIdentifySession::state(const std::size_t index) const {
    const auto& album = albums_[index];
    if (album.staged) {
        return State::staged;
    }
    if (album.applied) {
        return State::staging;
    }
    if (album.skipped) {
        return State::skipped;
    }
    if (ready(album)) {
        return State::ready;
    }
    if (!album.started) {
        return State::waiting;
    }
    if (album.session->busy() ||
        (album.session->candidates().empty() && album.session->discogsToCome())) {
        return State::looking_up;
    }
    return album.session->candidates().empty() ? State::nothing_found : State::found;
}

QString MultiIdentifySession::stateText(const std::size_t index) const {
    if (index >= albums_.size()) {
        return {};
    }
    const auto& album = albums_[index];
    if (!album.refusal.isEmpty() && !album.applied && !album.skipped) {
        return album.refusal;
    }
    switch (state(index)) {
    case State::waiting:
        return QStringLiteral("Waiting");
    case State::looking_up:
        return album.session->busy() ? QStringLiteral("Looking up…")
                                     : QStringLiteral("Not on MusicBrainz · asking Discogs…");
    case State::found: {
        if (!album.note.isEmpty()) {
            return album.note;
        }
        const auto versions = album.session->candidates().size();
        return versions == 1U ? QStringLiteral("1 version")
                              : QStringLiteral("%1 versions").arg(versions);
    }
    case State::nothing_found:
        return album.note.isEmpty() ? QStringLiteral("Nothing found") : album.note;
    case State::ready: {
        // Which version: its row's.
        const auto row = album.session->matchedRow();
        const auto& rows = album.session->candidates();
        if (row < 0 || static_cast<std::size_t>(row) >= rows.size()) {
            return QStringLiteral("✓");
        }
        const auto& chosen = rows[static_cast<std::size_t>(row)];
        return chosen.media.isEmpty() ? QStringLiteral("✓ %1").arg(chosen.album)
                                      : QStringLiteral("✓ %1 · %2").arg(chosen.album, chosen.media);
    }
    case State::skipped:
        return QStringLiteral("Skipped");
    case State::staging:
        return QStringLiteral("Staging…");
    case State::staged:
        return QStringLiteral("Staged");
    }
    return {};
}

QString MultiIdentifySession::refusal(const std::size_t index) const {
    return index < albums_.size() ? albums_[index].refusal : QString{};
}

void MultiIdentifySession::setCurrent(const std::size_t index) {
    if (index >= albums_.size()) {
        return;
    }
    current_ = index;
    lookUp(index);
    lookAhead();
    emit changed();
}

void MultiIdentifySession::setSkipped(const std::size_t index, const bool skipped) {
    if (index >= albums_.size() || albums_[index].applied) {
        return;
    }
    albums_[index].skipped = skipped;
    emit changed();
}

std::size_t MultiIdentifySession::readyCount() const {
    return static_cast<std::size_t>(std::ranges::count_if(albums_, [this](const Album& album) {
        return !album.skipped && !album.applied && ready(album);
    }));
}

void MultiIdentifySession::lookUp(const std::size_t index) {
    auto& album = albums_[index];
    if (album.started || album.applied) {
        return;
    }
    album.started = true;
    // Its tagged release, else a search by its tags; an album of untagged
    // files is the person's to search for, or to fingerprint.
    if (!album.files.release_id.isEmpty()) {
        album.session->start();
    } else if (!album.files.artist.isEmpty() || !album.files.release.isEmpty()) {
        album.session->search(album.files.artist, album.files.release);
    } else {
        album.note = QStringLiteral("No tags to search by");
    }
}

void MultiIdentifySession::lookAhead() {
    if (current_ < albums_.size()) {
        albums_[current_].session->askDiscogs();
    }
    // One at a time, besides the one shown: MusicBrainz is asked once a
    // second, and the one shown is asked first.
    for (std::size_t index = 0; index < albums_.size(); ++index) {
        if (index != current_ && albums_[index].started && albums_[index].session->busy()) {
            return;
        }
    }
    for (std::size_t step = 1U; step < albums_.size(); ++step) {
        const auto index = (current_ + step) % albums_.size();
        if (!albums_[index].started && !albums_[index].applied) {
            lookUp(index);
            // One with nothing to search by asks nothing: on to the next.
            if (albums_[index].session->busy()) {
                return;
            }
        }
    }
    // Discogs last, and only for what MusicBrainz does not have: it takes a
    // second a question however near MusicBrainz is. Any other album asks it
    // once it is shown.
    if (std::ranges::any_of(albums_, [](const Album& album) {
            return album.session->busy() || album.session->askingDiscogs();
        })) {
        return;
    }
    for (std::size_t step = 1U; step < albums_.size(); ++step) {
        const auto& album = albums_[(current_ + step) % albums_.size()];
        if (!album.skipped && !album.applied && album.session->candidates().empty() &&
            album.session->discogsToCome()) {
            album.session->askDiscogs();
            return;
        }
    }
}

void MultiIdentifySession::apply() {
    refused_ = false;
    applied_.clear();
    for (std::size_t index = 0; index < albums_.size(); ++index) {
        auto& album = albums_[index];
        if (album.skipped || album.applied || !ready(album)) {
            continue;
        }
        // Its pairing, as proposals: queued by the accepted connection.
        const auto queued = to_stage_.size();
        album.session->match()->stage();
        if (to_stage_.size() > queued) {
            album.applied = true;
            album.refusal.clear();
            applied_.push_back(index);
        } else {
            album.refusal =
                QStringLiteral("Could not be staged: %1").arg(album.session->match()->status());
        }
    }
    emit changed();
    stageNext();
}

void MultiIdentifySession::stageNext() {
    if (staging_ || to_stage_.empty() || tagger_.isNull() || !tagger_->canStageProposals()) {
        return;
    }
    auto [index, proposals] = std::move(to_stage_.front());
    to_stage_.pop_front();
    staging_ = index;
    tagger_->applyMusicBrainzProposals(std::move(proposals));
}

void MultiIdentifySession::settled(const bool staged) {
    if (!staging_) {
        return;
    }
    auto& album = albums_[*staging_];
    staging_.reset();
    if (staged) {
        album.staged = true;
    } else {
        // Back to the person, saying why.
        album.applied = false;
        refused_ = true;
        const auto why = tagger_.isNull() ? QString{} : tagger_->status();
        album.refusal = why.isEmpty() ? QStringLiteral("Could not be staged")
                                      : QStringLiteral("Could not be staged: %1").arg(why);
    }
    emit changed();
    stageNext();
    if (!staging()) {
        // Every album applied taken: done. One the tagger refused keeps the
        // window open, saying why.
        if (!refused_ && std::ranges::any_of(albums_, &Album::staged)) {
            // Their covers, by the tagger, once the window has gone.
            if (fetch_covers_ && !tagger_.isNull()) {
                std::vector<std::vector<std::size_t>> covers;
                for (const auto index : std::exchange(applied_, {})) {
                    if (albums_[index].staged) {
                        covers.push_back(albums_[index].files.items);
                    }
                }
                tagger_->fetchCovers(std::move(covers));
            }
            emit finished();
        }
        if (released_) {
            deleteLater();
        }
    }
}

void MultiIdentifySession::release() {
    released_ = true;
    if (!staging()) {
        deleteLater();
    }
}

} // namespace trackknife::bench
