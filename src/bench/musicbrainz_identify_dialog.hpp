// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "bench/musicbrainz_lookup.hpp"
#include "workspace/tagger_session.hpp"

#include <QString>

#include <cstddef>
#include <functional>
#include <vector>

class QDialog;
class QWidget;

namespace trackknife::bench {

// The in-app identification surface embedded directly inside the tag editor
// window (no nested modal): text search needing no MusicBrainz id, every
// release version presented as a distinct candidate, and the chosen version
// staged into the tagger's draft as proposals. Never writes anything itself.
// Calls `on_done` when finished staging or when the user returns to fields.
[[nodiscard]] QWidget* createMusicBrainzIdentifyView(TaggerSession& tagger,
                                                     MusicBrainzLookupService service,
                                                     std::vector<TaggerSession::Identify> albums,
                                                     std::function<void()> on_done,
                                                     QWidget* parent);

// Tracks that are no files yet -- a CD's -- to find a release for.
struct DiscForIdentify {
    QString artist;
    QString album;
    // A release to start on, by its MBID or link; empty to search.
    QString release;
    std::vector<musicbrainz::LocalTrackDescriptor> tracks;
    // What each track is called in the pairing.
    std::vector<QString> labels;
};
struct ChosenRelease {
    QString release_id;
    // Which of its discs the tracks are, from 1.
    std::size_t medium{0U};
};
// Identify's search and pairing for such tracks, ending in Choose rather
// than staging tags: `chosen` is given the release and disc.
[[nodiscard]] QDialog* createReleaseChooserDialog(MusicBrainzLookupService service,
                                                  DiscForIdentify disc,
                                                  std::function<void(ChosenRelease)> chosen,
                                                  QWidget* parent);

} // namespace trackknife::bench
