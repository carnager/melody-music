// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// What plays, told to the desktop -- media keys and the track-change
// notification, through MPRIS -- and to Last.fm, for an engine that does not
// scrobble itself. Part of a Workspace, which it reads what plays from.

#include "bench/desktop_media_session.hpp"
#include "bench/engine_key.hpp"
#include "bench/engine_playback.hpp"
#include "bench/lastfm_service.hpp"
#include "bench/local_list_model.hpp"

#include <QElapsedTimer>
#include <QObject>
#include <QString>

class QTimer;

namespace trackknife::bench {

class Workspace;

class DesktopPresence final : public QObject {
    Q_OBJECT

  public:
    explicit DesktopPresence(Workspace& workspace);

    // Last.fm, signed in as this window's account: listens credited from
    // what the engine followed reports, unless it scrobbles itself.
    void startLastFm();
    void sampleLastFm(const EnginePlayback::State& state);
    // What plays, as MPRIS and the track-change notification show it.
    // What the desktop -- media keys, the notification -- is told of what an
    // engine reports.
    [[nodiscard]] MprisPlaybackState desktopStateOf(const EnginePlayback::State& engine);
    void publishDesktopState();
    // The play order as MPRIS names it: repeat and single together loop the
    // track ("Track"), repeat alone the list ("Playlist"), else "None"; and
    // shuffled is random or album random. Set from the desktop, the modes
    // follow and every engine is told.
    [[nodiscard]] QString loopStatus() const;
    void setLoopStatus(const QString& status);
    [[nodiscard]] bool shuffled() const;
    void setShuffled(bool shuffled);
    // The playing album's cover as a file the desktop can read -- written
    // once per album into the cache, the last one removed -- or empty.
    [[nodiscard]] QString desktopCoverPath(const LocalTrackRow& track, const EngineKey& engine);

    DesktopMediaSession* mpris_{nullptr};
    // The cover file given to the desktop, and which album it is.
    QString desktop_cover_key_;
    // A new track's cover still being fetched, by group key, and the track
    // whose notification waits for it -- briefly: a notification without its
    // cover, for an album no open list had shown yet (queued from
    // melody-cli, say), looked broken.
    QString desktop_cover_waiting_;
    // The engine plays an entry no list here holds yet: its queue is on its
    // way (another client -- melody-cli -- queued it).
    bool desktop_track_unknown_{false};
    QString notification_waiting_track_;
    // Waited for long enough: this track's notification goes as it is.
    QString notification_cover_given_up_;
    QTimer* notification_wait_{nullptr};
    QElapsedTimer notification_waited_;
    QString desktop_cover_path_;
    LastFmService* lastfm_{};
    QElapsedTimer lastfm_clock_;
    qint64 lastfm_sample_time_{-1000};
    QString lastfm_user_;
    // Whether the playing entry's file is in its engine's library, for
    // scrobbling only the library's tracks; asked once per entry.
    bool lastfm_library_only_{false};
    QString lastfm_library_entry_;
    bool lastfm_in_library_{false};

  private:
    Workspace& workspace_;
};

} // namespace trackknife::bench
