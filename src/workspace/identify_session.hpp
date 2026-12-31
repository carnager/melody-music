// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "bench/musicbrainz_lookup.hpp"
#include "trackknife/core/cancellation.hpp"
#include "trackknife/metadata/proposal.hpp"
#include "trackknife/musicbrainz/matching.hpp"
#include "trackknife/musicbrainz/proposal_bridge.hpp"
#include "workspace/tagger_session.hpp"

#include <QObject>
#include <QPointer>
#include <QString>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace trackknife::bench {

// Pairing the selected files with a release's tracks: suggested
// by similarity off the UI thread, then changed by moving files up and
// down, leaving one unmatched, or ordering them by filename; the pairs are
// staged as proposals. MusicBrainz tracks stay in album order.
//
// The files of the selection's other albums may be offered too,
// listed after the album's own and never placed by the suggestion; one put
// on a track is staged with the album, and leaves the album it was in.
class TrackMatchSession final : public QObject {
    Q_OBJECT

  public:
    // A row: a local file (or a gap) beside the album track at the same row.
    struct Row {
        QString file;
        QString file_tool_tip;
        QString length;
        QString pairing;
        QString pairing_tool_tip;
        bool paired{false};
        // A file of another album, offered and not placed.
        bool other{false};
        // A gap: a track without a file, which a file dropped on fills.
        bool gap{false};
        QString track;
        QString track_length;
        // The album track's disc and number, its title alone, and
        // its disc's heading; 0 for a row below the album's tracks.
        std::size_t disc{0};
        std::size_t number{0};
        QString title;
        QString disc_heading;
        // The file's length against the track's, in seconds, where both are
        // known; far apart, the pairing is worth a look.
        std::optional<int> delta_seconds;
        bool doubtful{false};
        // How well the file fits its track -- green, orange, red,
        // as Picard colours a pair; none for a gap or a file on no track.
        std::optional<musicbrainz::PairFit> fit;
    };
    // A release track by its disc and its number on it.
    using TrackKey = std::pair<std::size_t, std::size_t>;

    // `other_albums`: for the last files, one each, the album each is in --
    // offered, not the album's own.
    TrackMatchSession(musicbrainz::Release release,
                      std::vector<musicbrainz::LocalTrackDescriptor> local_tracks,
                      std::vector<QString> local_paths, std::vector<std::size_t> item_indexes,
                      QObject* parent = nullptr, std::vector<QString> other_albums = {});
    ~TrackMatchSession() override;

    [[nodiscard]] QString heading() const;
    // How the pairs fit, in words: "All 11 fit", "9 fit · 1 worth
    // a look · 1 likely wrong"; empty until the pairing is ready.
    [[nodiscard]] QString fitSummary() const;
    [[nodiscard]] QString status() const { return status_; }
    [[nodiscard]] std::size_t trackCount() const { return alignment_.release_tracks.size(); }
    [[nodiscard]] bool ready() const { return ready_; }
    [[nodiscard]] const std::vector<Row>& rows() const { return rows_; }
    [[nodiscard]] bool canMoveUp(int row) const;
    [[nodiscard]] bool canMoveDown(int row) const;
    [[nodiscard]] bool canUnmatch(int row) const;
    [[nodiscard]] bool canStage() const;

    // A file dropped on a gap: put in it, the rows around keeping their
    // places; where it was is left a gap, or goes when below the tracks.
    void fillGap(std::size_t from, std::size_t gap);
    [[nodiscard]] bool isGap(std::size_t row) const;
    // A file put on the album track at `track`: in its gap, or swapped with
    // the file there.
    void placeOn(std::size_t from, std::size_t track);
    // The files on disc `from`'s tracks put on disc `to`'s, track
    // for track; any there take their places.
    void moveDisc(std::size_t from, std::size_t to);
    // The discs with a file of this album on them, in order.
    [[nodiscard]] std::vector<std::size_t> discsWithFiles() const;
    [[nodiscard]] std::size_t discTrackCount(std::size_t disc) const;
    // The release's tracks this album's files are on.
    [[nodiscard]] std::set<TrackKey> pairedTracks() const;
    [[nodiscard]] const std::string& releaseId() const { return release_.id; }
    // Tracks another album of the same Identify already has. Set
    // before the suggested matches are ready, a file aligned to one goes to
    // a track of the same title elsewhere in the release -- the other disc
    // of a set whose discs repeat each other -- and gaps are filled with the
    // others first.
    void avoid(std::set<TrackKey> tracks) { avoid_ = std::move(tracks); }
    void move(int row, int direction);
    // Below the album's tracks, leaving a gap; it gets no tags.
    void unmatch(int row);
    // Paired in natural filename order, or the selection's own.
    void resetOrder(bool by_filename);
    void stage();

  signals:
    // The rows changed; `select` is the row to make current, or -1.
    void changed(int select);
    void accepted(metadata::MetadataProposalSet proposals);

  private:
    [[nodiscard]] QString localPath(std::size_t local) const;
    [[nodiscard]] QString trackLabel(std::size_t target) const;
    void refresh(std::optional<std::size_t> selected = std::nullopt);

    musicbrainz::Release release_;
    std::vector<musicbrainz::LocalTrackDescriptor> local_tracks_;
    std::vector<QString> local_paths_;
    std::vector<std::size_t> item_indexes_;
    std::vector<QString> other_albums_;
    // The album's own files come first, then those offered.
    std::size_t own_count_{0U};
    musicbrainz::ReleaseAlignment alignment_;
    std::vector<std::optional<std::size_t>> assignments_;
    std::vector<std::optional<std::size_t>> slots_;
    std::vector<Row> rows_;
    std::set<TrackKey> avoid_;
    QString status_;
    bool ready_{false};
    core::CancellationSource cancellation_;
};

// Identifying the selected files with MusicBrainz: a
// text search needing no MusicBrainz tags, or audio fingerprints through
// AcoustID, each release version its own candidate; the chosen one opens a
// TrackMatchSession. It never writes anything itself.
//
// A release named by its link or id is looked up rather than
// searched for -- typed where the search is, or the one the files are
// tagged with, looked up by start() -- with its album's other versions
// beneath it; a release group's link lists them all.
//
// Where the service has a Discogs token, a search asks Discogs
// after MusicBrainz and lists its releases after MusicBrainz's; a Discogs
// release's link or [rN] -- typed, or tagged -- is looked up there, its
// master's versions beneath it, and a master's link lists them.
class IdentifySession final : public QObject {
    Q_OBJECT

  public:
    struct Candidate {
        QString match;
        QString match_tool_tip;
        QString album;
        QString album_tool_tip;
        QString artist;
        QString tracks;
        QString media;
        QString version;
    };

    IdentifySession(MusicBrainzLookupService service,
                    std::vector<musicbrainz::LocalTrackDescriptor> local_tracks,
                    std::vector<QString> local_paths, std::vector<std::size_t> item_indexes,
                    QString initial_artist, QString initial_release, QString tagged_release = {},
                    QObject* parent = nullptr);
    ~IdentifySession() override;

    [[nodiscard]] QString initialArtist() const { return initial_artist_; }
    [[nodiscard]] QString initialRelease() const { return initial_release_; }
    [[nodiscard]] QString status() const { return status_; }
    [[nodiscard]] bool busy() const { return busy_; }
    [[nodiscard]] bool canSearch() const { return !busy_; }
    [[nodiscard]] bool canScan() const;
    [[nodiscard]] const std::vector<Candidate>& candidates() const { return rows_; }
    // The row to start on once there are results; -1 for none.
    [[nodiscard]] int suggested() const { return suggested_; }
    [[nodiscard]] TrackMatchSession* match() const { return match_; }

    // The release the files are tagged with, looked up, where there is one.
    void start();
    // Searched for -- or, where either names a release by its link or id,
    // that release looked up.
    void search(const QString& artist, const QString& release);
    // A search's second half, its releases listed after MusicBrainz's: asked
    // when whoever holds the session says so, and nothing waits for it.
    void askDiscogs();
    [[nodiscard]] bool discogsToCome() const { return discogs_ != Discogs::none; }
    [[nodiscard]] bool askingDiscogs() const { return discogs_ == Discogs::asking; }
    void scan();
    // The candidate at `row`, its track list loaded to be matched.
    void use(int row);
    // The candidate at `row` previewed: loaded as use() does -- once what
    // is loading has come, when something is.
    void preview(int row);
    // The row whose matching match() is; -1 for none.
    [[nodiscard]] int matchedRow() const { return matched_row_; }
    // From matching back to the candidates.
    void back();

  signals:
    void changed();
    void matchOpened(trackknife::bench::TrackMatchSession* match);
    void matchClosed();
    void accepted(metadata::MetadataProposalSet proposals);

  private:
    void setBusy(bool busy);
    // Before something else is looked for.
    void clearFound();
    void scanFile(std::size_t position);
    void finishScan();
    void loadScanCandidate(std::size_t rank);
    void finishSearch(core::Result<QByteArray> body);
    // `by_title`: by the album's title alone, the artist's kept -- asked
    // again so where Discogs knows the artist by another name ("The Neon
    // Droid" for "Neon Droid") and found nothing.
    void searchDiscogs(bool by_title);
    void finishDiscogsSearch(core::Result<QByteArray> body, bool by_title);
    // What the search said, of the sources that have answered.
    void sayFound();
    void finishLookup(musicbrainz::ReleaseSource source, core::Result<QByteArray> body);
    // The release a row is, with its tracks: its matching opened.
    void opened(core::Result<musicbrainz::Release> release);
    // What named the release or album looked up.
    enum class Named : std::uint8_t { tagged, release, group };
    void lookUp(musicbrainz::ReleaseSource source, const std::string& release_id, bool tagged);
    void finishReleaseLookup(musicbrainz::ReleaseSource source, core::Result<QByteArray> body,
                             bool tagged);
    // A release group's releases -- or a Discogs master's versions: every
    // version of the album, after the release named where one was.
    void lookUpGroup(musicbrainz::ReleaseSource source, const std::string& group_id, Named named);
    void finishGroup(musicbrainz::ReleaseSource source, core::Result<QByteArray> body, Named named);

    MusicBrainzLookupService service_;
    std::vector<musicbrainz::LocalTrackDescriptor> local_tracks_;
    std::vector<QString> local_paths_;
    std::vector<std::size_t> item_indexes_;
    QString initial_artist_;
    QString initial_release_;
    QString tagged_release_;
    // The search made, for Discogs after MusicBrainz, and what MusicBrainz
    // said where it failed.
    QString searched_artist_;
    QString searched_release_;
    QString musicbrainz_failure_;
    QString discogs_failure_;
    enum class Discogs : std::uint8_t { none, waiting, asking };
    Discogs discogs_{Discogs::none};
    // Which search the candidates are of.
    std::size_t search_{0U};
    std::vector<musicbrainz::Release> candidates_;
    // Parallel to rows_: the candidate each row is.
    std::vector<std::size_t> row_candidates_;
    std::vector<Candidate> rows_;
    int suggested_{-1};
    QString status_;
    bool busy_{false};
    std::map<std::string, std::set<std::size_t>> scan_votes_;
    std::vector<std::pair<std::string, std::size_t>> scan_candidates_;
    std::size_t scan_matched_files_{0U};
    QPointer<TrackMatchSession> match_;
    int matched_row_{-1};
    int loading_row_{-1};
    // What was said of the versions, said again once one has loaded.
    QString listed_status_;
    // Previewed while something loaded: loaded next.
    std::optional<int> wanted_row_;
    // The matching shown goes: its candidates are about to be replaced.
    void dropMatch();
};

// Identify over the albums a tagger's files hold, one at a time,
// each its own IdentifySession -- its own search, versions and matching.
// Those ahead of the one shown are looked up in the background, one at a
// time, from their tagged release or their tags, so each is there when it
// is reached. The version previewed for an album, and its pairing, is its
// choice; apply() stages every album with one into the tagger's draft --
// but those skipped -- one after another, written with the tagger's Write.
class MultiIdentifySession final : public QObject {
    Q_OBJECT

  public:
    enum class State : std::uint8_t {
        waiting,
        looking_up,
        found,
        nothing_found,
        // A version previewed and paired: applied with the others.
        ready,
        skipped,
        // Applied, waiting for the tagger to take it.
        staging,
        staged,
    };

    MultiIdentifySession(TaggerSession& tagger, MusicBrainzLookupService service,
                         std::vector<TaggerSession::Identify> albums, QObject* parent = nullptr);
    ~MultiIdentifySession() override;

    [[nodiscard]] std::size_t count() const { return albums_.size(); }
    [[nodiscard]] IdentifySession* album(std::size_t index) const;
    // "Artist — Album", as its tags say, else its first file's folder.
    [[nodiscard]] QString name(std::size_t index) const;
    [[nodiscard]] State state(std::size_t index) const;
    [[nodiscard]] QString stateText(std::size_t index) const;
    // Why the album could not be staged when last applied; empty when it was.
    [[nodiscard]] QString refusal(std::size_t index) const;
    [[nodiscard]] std::size_t current() const { return current_; }
    // The album shown: looked up at once if it has not been.
    void setCurrent(std::size_t index);
    // Several albums identified as one release -- the CDs of a box, each an
    // album by its tags -- in the place of the first; and apart again. Not
    // those applied.
    [[nodiscard]] bool canJoin(const std::vector<std::size_t>& indexes) const;
    void join(std::vector<std::size_t> indexes);
    [[nodiscard]] bool canSplit(std::size_t index) const;
    void split(std::size_t index);
    // Left out of apply(), or back in.
    void setSkipped(std::size_t index, bool skipped);
    // The albums apply() would stage.
    [[nodiscard]] std::size_t readyCount() const;
    // Every album ready staged into the tagger's draft, one after another;
    // finished() once all are.
    void apply();
    // Applied albums not yet taken by the tagger.
    [[nodiscard]] bool staging() const { return staging_.has_value() || !to_stage_.empty(); }
    // Goes once nothing it was given is left to stage: the window that
    // showed it may close before.
    void release();
    // Once the albums applied are staged, their front covers
    // fetched from the Cover Art Archive by the tagger.
    void setFetchCovers(bool fetch) { fetch_covers_ = fetch; }

  signals:
    void changed();
    // Albums joined or split: others are at the indexes. The sessions of those
    // gone are deleted once this returns.
    void albumsChanged();
    // Every album applied is staged.
    void finished();

  private:
    struct Album {
        TaggerSession::Identify files;
        // The albums it was joined from; none, it is one as grouped.
        std::vector<TaggerSession::Identify> parts;
        QPointer<IdentifySession> session;
        bool started{false};
        bool skipped{false};
        bool applied{false};
        bool staged{false};
        // Nothing to search by.
        QString note;
        QString refusal;
    };
    [[nodiscard]] bool ready(const Album& album) const;
    [[nodiscard]] Album albumOf(TaggerSession::Identify files,
                                std::vector<TaggerSession::Identify> parts);
    [[nodiscard]] std::size_t indexOf(const IdentifySession* session) const;
    // `made` in the place of the albums at `indexes`, ascending.
    void replace(const std::vector<std::size_t>& indexes, std::vector<Album> made);
    void lookUp(std::size_t index);
    void lookAhead();
    void stageNext();
    void settled(bool staged);

    QPointer<TaggerSession> tagger_;
    MusicBrainzLookupService service_;
    std::vector<Album> albums_;
    std::size_t current_{0U};
    std::deque<std::pair<std::size_t, metadata::MetadataProposalSet>> to_stage_;
    std::optional<std::size_t> staging_;
    // The tagger refused one of the albums applied last: said, not closed.
    bool refused_{false};
    bool released_{false};
    bool fetch_covers_{false};
    // The albums the last apply() staged, for their covers.
    std::vector<std::size_t> applied_;
};

} // namespace trackknife::bench
