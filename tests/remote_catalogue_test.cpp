// SPDX-License-Identifier: GPL-3.0-only

// The same interface, backed locally and remotely, answering the
// same. This is the test that makes a connection profile a real choice rather
// than a hope -- the workspace programs against engine::Catalogue, so anything
// the two implementations disagree about is a bug the workspace would see.

#include "engine_access.hpp"
#include "test_checks.hpp"
#include "trackknife/engine/catalogue_methods.hpp"
#include "trackknife/engine/job_methods.hpp"
#include "trackknife/engine/local_catalogue.hpp"
#include "trackknife/engine/remote_catalogue.hpp"
#include "trackknife/engine/server.hpp"
#include "trackknife/query/tkq.hpp"

#include <algorithm>
#include <atomic>
#include <barrier>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

namespace engine = trackknife::engine;
namespace protocol = trackknife::protocol;
namespace core = trackknife::core;
namespace query = trackknife::query;
namespace persistence = trackknife::persistence;

using checks::require;

// Every assertion runs against whichever implementation it is handed, so a
// divergence shows up as the same case failing on one side only.
void a_catalogue_behaves_the_same_either_side(engine::Catalogue& catalogue,
                                              const std::string& label) {
    const auto roots = catalogue.roots();
    require(roots.has_value(), label + ": roots must succeed");
    require(roots->empty(), label + ": a fresh catalogue has no roots");

    auto compiled = query::compile_tkq("artist HAS nothing-matches-this");
    require(compiled.has_value(), label + ": the query must compile");
    const auto paths = catalogue.filter_paths(*compiled);
    require(paths.has_value(), label + ": a query matching nothing still succeeds");
    require(paths->empty(), label + ": and returns no paths");

    // Ratings are 64-character content hashes; an unrated one reads back as
    // zero rather than as an absence the caller must interpret.
    const std::string rated(64U, 'a');
    const std::string unrated(64U, 'b');
    require(catalogue.set_rating(rated, false, 7).has_value(), label + ": storing a rating");
    const auto ratings = catalogue.ratings({rated, unrated});
    require(ratings.has_value(), label + ": reading ratings");
    require(ratings->size() == 2U, label + ": one per hash, in order");
    require((*ratings)[0] == 7U, label + ": the stored rating comes back");
    require((*ratings)[1] == 0U, label + ": an unrated hash is zero");

    // A missing cover is a success carrying nothing, not a not_found.
    const auto artwork = catalogue.artwork_source("no-such-album");
    require(artwork.has_value(), label + ": a missing cover is not an error");
    require(!artwork->has_value(), label + ": and carries no source");

    // Lyrics are read only for what the library has.
    require(!catalogue.lyrics("/not/in/the/library.flac"),
            label + ": lyrics of a file outside the library are refused");

    // A malformed rating identity is refused by the engine either way, so a
    // client cannot store a row nothing can find.
    const auto bad = catalogue.set_rating("too-short", false, 3);
    require(!bad, label + ": a short hash is refused");
    require(bad.error().code == core::ErrorCode::invalid_argument, label + ": as a bad argument");

    // Browsing an empty library is a success with nothing in it.
    const auto artists = catalogue.query({});
    require(artists.has_value(), label + ": browsing must succeed");
    require(artists->entries.empty(), label + ": an empty library has no artists");
    require(!artists->more, label + ": and no further page");

    // A folder with no music in it holds nothing, either side.
    const auto nowhere = catalogue.folder("/no/such/folder");
    require(nowhere.has_value(), label + ": a folder can be asked for");
    require(nowhere->folders.empty() && nowhere->tracks.empty(),
            label + ": and an empty one is empty");

    const auto browse_paths = catalogue.paths({});
    require(browse_paths.has_value(), label + ": listing paths must succeed");
    require(browse_paths->empty(), label + ": with nothing to list");
}

// Adding a folder and scanning it, which is the whole point of pointing at an
// engine: a remote scan must reach the engine's files, report progress from
// its events, and leave the library populated.
void adding_and_scanning_a_folder_works(engine::Catalogue& catalogue, const std::string& label,
                                        const std::filesystem::path& music) {
    require(catalogue.add_root(music.string()).has_value(), label + ": adding a root");
    const auto roots = catalogue.roots();
    require(roots.has_value() && roots->size() == 1U, label + ": the root is listed");
    require((*roots)[0].raw_path == music.string(), label + ": with the path given");

    persistence::LibraryScanProgress progress;
    const auto scanned = catalogue.scan({}, progress);
    require(scanned.has_value(), label + ": scanning must succeed");
    require(!scanned->cancelled, label + ": and not report a cancellation nobody asked for");
    // The counters the caller polls must be filled either way; a remote scan
    // that finishes silently is indistinguishable from one that did nothing.
    require(progress.visited.load() > 0U, label + ": the scan visited something");
    // The fake track.flac is named, with why, either side.
    require(scanned->incomplete, label + ": an unreadable file leaves the scan incomplete");
    require(progress.failed.load() == 1U, label + ": and is counted");
    require(scanned->unreadable.size() == 1U, label + ": and named");
    require(scanned->unreadable[0].raw_path == (music / "track.flac").string(),
            label + ": by its path, exactly");
    require(!scanned->unreadable[0].reason.empty(), label + ": with a reason");

    // Searching is what the library search box runs, and it is the step that
    // finds results at all -- cached facts are only useful once something has
    // been found.
    auto search = query::compile_tkq("anthrax");
    require(search.has_value(), label + ": the search must compile");
    const auto found = catalogue.filter(*search, 0U, 50U);
    require(found.has_value(), label + ": searching must succeed");
    require(!found->more, label + ": a small library has no further page");

    // Cached facts must survive the crossing, or a search result against an
    // engine comes back as paths with no metadata -- which reads as a broken
    // library rather than a missing method.
    persistence::LibraryQuery tracks_query;
    tracks_query.kind = persistence::LibraryEntryKind::track;
    const auto indexed = catalogue.paths(tracks_query);
    require(indexed.has_value(), label + ": listing indexed tracks");
    if (!indexed->empty()) {
        const auto facts = catalogue.cached_tracks(*indexed);
        require(facts.has_value(), label + ": reading cached facts");
        require(facts->size() == indexed->size(), label + ": one per path, in order");
        require((*facts)[0].raw_path == (*indexed)[0], label + ": paths survive exactly");
        auto asked = *indexed;
        asked.push_back("/not/there.flac");
        const auto technicals = catalogue.technicals(asked);
        require(technicals && technicals->size() == asked.size() && !technicals->back(),
                label + ": technicals, one per path, none for no file");
        require(technicals->front() && technicals->front()->codec == (*facts)[0].facts.codec &&
                    technicals->front()->sample_rate == (*facts)[0].facts.sample_rate,
                label + ": as the index has them");
        const auto unchanged = catalogue.refresh(*indexed, {}, true);
        require(unchanged && *unchanged == 0U,
                label + ": changed-only refresh skips unchanged files");
        const auto reread = catalogue.refresh(*indexed);
        require(reread && *reread == indexed->size(),
                label + ": ordinary refresh still reads every file");
        // Absent history is null, not zeroes: unavailable and never-played are
        // different answers.
        require(!(*facts)[0].facts.history.has_value() || (*facts)[0].facts.history->size() == 6U,
                label + ": history is absent or complete");
        // Lyrics cross whole, times and text, plain or synced.
        auto sidecar = std::filesystem::path{(*indexed)[0]}.replace_extension(".lrc");
        std::ofstream{sidecar} << "[00:01.00]One\n[00:02.00]\n";
        const auto lyrics = catalogue.lyrics((*indexed)[0]);
        require(lyrics && *lyrics && (*lyrics)->synced && (*lyrics)->source == "sidecar",
                label + ": synced lyrics from beside the file");
        require(((*lyrics)->lines ==
                 std::vector<trackknife::metadata::LyricsLine>{{.time_ms = 1'000, .text = "One"},
                                                               {.time_ms = 2'000, .text = ""}}),
                label + ": every line, an empty one too");
        std::ofstream{sidecar, std::ios::trunc} << "Just words\n";
        const auto words = catalogue.lyrics((*indexed)[0]);
        require(words && *words && !(*words)->synced && (*words)->lines.size() == 1U &&
                    !(*words)->lines[0].time_ms,
                label + ": plain lyrics have no times");
        std::filesystem::remove(sidecar);
        const auto none = catalogue.lyrics((*indexed)[0]);
        require(none && !*none, label + ": and none is none");
    }

    // The engine selects -- here one group of everything,
    // whole, and a shuffled sample of one -- leaving out what is
    // excluded, and tells how many matched.
    engine::DynamicSelection grouped;
    grouped.query = "ALL";
    grouped.limit = 500U;
    grouped.group_by = "one";
    grouped.groups = 1U;
    const auto whole = catalogue.select(grouped);
    require(whole.has_value(), label + ": selecting a group");
    require(whole->matched == indexed->size(), label + ": everything matched");
    require(whole->paths == *indexed, label + ": the one group, whole, in library order");
    engine::DynamicSelection sample;
    sample.query = "ALL";
    sample.limit = 1U;
    sample.shuffle = true;
    const std::set<std::string> excluded =
        indexed->empty() ? std::set<std::string>{} : std::set<std::string>{(*indexed)[0]};
    const auto one = catalogue.select(sample, excluded);
    require(one.has_value(), label + ": selecting a sample");
    require(one->paths.size() == std::min<std::size_t>(1U, indexed->size() - excluded.size()),
            label + ": as many as asked for");
    require(one->paths.empty() || !excluded.contains(one->paths[0]),
            label + ": never what is excluded");
    engine::DynamicSelection ungroupable;
    ungroupable.query = "ALL";
    ungroupable.groups = 1U;
    require(!catalogue.select(ungroupable), label + ": groups need an expression");

    require(catalogue.remove_root(music.string()).has_value(), label + ": removing a root");
    const auto after = catalogue.roots();
    require(after.has_value() && after->empty(), label + ": the root is gone");
}

// History crosses as the fields the lookup keys on rather than a whole
// ListItem. One row per source in order, because a mismatch would silently
// give a track another track's play count.
void history_crosses_with_its_sources(engine::Catalogue& catalogue, const std::string& label) {
    // A source without a revision is refused: history is keyed by identity,
    // and an unrevisioned path cannot be told apart from a different file at
    // the same place. That is why the revision crosses the wire.
    const core::LocalSourceRevision revision{.device = 1U,
                                             .inode = 2U,
                                             .size = 3U,
                                             .modification_time_seconds = 4,
                                             .modification_time_nanoseconds = 5};

    persistence::LibraryHistorySource first;
    first.source.source_reference = "/music/a.flac";
    first.source.source_revision = revision;
    persistence::LibraryHistorySource second;
    second.source.source_reference = "/music/b.flac";
    second.source.source_revision = revision;
    second.source.source_selection = trackknife::formats::AudioSourceSelection{std::nullopt, 2};
    second.album_hash = std::string(64U, 'c');

    const auto facts = catalogue.history_facts({first, second});
    require(facts.has_value(), label + ": history must be readable");
    require(facts->size() == 2U, label + ": one row per source, in order");
    // Nothing has been played, so every count is zero rather than absent.
    require((*facts)[0][0] == 0, label + ": an unplayed track has no plays");
}

// A test engine answers with its input order, can truncate a reply or
// cancel after receiving the first batch. No timing assumptions.
void batched_reads(const std::filesystem::path& socket) {
    using protocol::Json;
    protocol::Dispatcher methods;
    core::CancellationSource stop;
    std::atomic_int calls{0};
    methods.on("catalogue.ratings", [&](const Json& params) -> core::Result<Json> {
        ++calls;
        const auto& hashes = params.at("hashes");
        auto ratings = Json::array();
        for (const auto& hash : hashes) {
            const auto code = hash.get_ref<const std::string&>().front();
            if (code == 'X') {
                stop.request_cancellation();
            } else if (code == 'Y') {
                continue;
            }
            ratings.push_back(code - '0');
        }
        return Json{{"ratings", std::move(ratings)}};
    });
    auto server = engine::Server::listen(socket, methods);
    require(server.has_value(), "batch test engine binds");
    (*server)->start();
    auto client = protocol::Client::connect(socket);
    require(client.has_value(), "batch test client connects");
    std::shared_ptr<protocol::Client> shared = std::move(*client);
    engine::RemoteCatalogue remote{shared};
    std::vector<std::string> hashes;
    std::vector<unsigned> expected;
    for (unsigned index = 0; index < 17'000U; ++index) {
        expected.push_back(index % 10U);
        hashes.emplace_back(64U, static_cast<char>('0' + index % 10U));
    }
    const auto ratings = remote.ratings(hashes);
    require(ratings && *ratings == expected && calls > 1, "batches preserve order and duplicates");
    calls = 0;
    hashes.front().front() = 'Y';
    const auto short_reply = remote.ratings(hashes);
    require(!short_reply && short_reply.error().code == core::ErrorCode::backend && calls == 1,
            "a missing rating stops the read before later results can shift");
    calls = 0;
    hashes.front().front() = 'X';
    const auto cancelled = remote.ratings(hashes, stop.token());
    require(!cancelled && cancelled.error().code == core::ErrorCode::cancelled && calls == 1,
            "cancelling after one batch prevents another request");
    shared->close();
    (*server)->stop();
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: remote_catalogue_test <fixture-dir>");
    const auto directory = std::filesystem::temp_directory_path() /
                           ("trackknife-remote-catalogue-" + core::StableId::random().to_string());
    std::filesystem::create_directory(directory);

    batched_reads(directory / "batch.sock");

    // The local side, and the engine that serves the remote side, share one
    // database: the point is that the same data answers the same either way.
    engine::LocalCatalogue local{directory / "library.sqlite3"};
    require(local.prepare().has_value(), "the catalogue must open");

    protocol::Dispatcher dispatcher;
    engine::register_catalogue_methods(dispatcher, local);
    const auto socket = directory / "engine.sock";
    auto server = engine::Server::listen(socket, dispatcher);
    require(server.has_value(), "the engine must bind");

    // A remote scan is a job, so the engine must actually offer jobs. Without
    // these the submission answers `unsupported`, which is what a client
    // talking to an engine that does not scan would correctly see.
    engine::JobRegistry jobs{(*server)->sink()};
    engine::JobCatalog job_catalogue;
    engine::register_catalogue_jobs(job_catalogue, local);
    engine::register_job_methods(dispatcher, jobs, job_catalogue);
    (*server)->start();

    auto client = protocol::Client::connect(socket);
    require(client.has_value(), "the client must connect");
    std::shared_ptr<protocol::Client> shared = std::move(*client);
    std::atomic_int opens{0};
    engine::RemoteCatalogue remote{[&] {
        ++opens;
        return shared;
    }};
    require(opens == 0, "making a catalogue does not block the caller on a connection");
    core::CancellationSource obsolete;
    obsolete.request_cancellation();
    const auto skipped = remote.query({}, obsolete.token());
    require(!skipped && skipped.error().code == core::ErrorCode::cancelled && opens == 0,
            "a superseded search does not open a deferred connection");
    core::CancellationSource closing;
    engine::RemoteCatalogue slow{[&] {
        closing.request_cancellation();
        return shared;
    }};
    const auto abandoned = slow.query({}, closing.token());
    require(!abandoned && abandoned.error().code == core::ErrorCode::cancelled && slow.roots(),
            "closing a search during connection leaves the next read usable");
    require(remote.roots().has_value() && remote.ratings({}).has_value() && opens == 1,
            "calls and chunked reads share the first connection");
    engine::RemoteCatalogue offline{[&]() -> engine::RemoteCatalogue::Connection {
        ++opens;
        return std::unexpected(
            core::Error{.code = core::ErrorCode::backend, .message = "offline", .context = {}});
    }};
    std::barrier start{2};
    std::string first_error;
    std::jthread reader{[&] {
        start.arrive_and_wait();
        const auto roots = offline.roots();
        if (!roots) {
            first_error = roots.error().message;
        }
    }};
    persistence::LibraryScanProgress counters;
    start.arrive_and_wait();
    const auto scanned = offline.scan({}, counters);
    reader.join();
    require(!scanned && first_error == "offline" && scanned.error().message == "offline" &&
                opens == 2,
            "concurrent calls and jobs share the first failure without retrying");

    a_catalogue_behaves_the_same_either_side(local, "local");
    a_catalogue_behaves_the_same_either_side(remote, "remote");

    // A folder with one real file, so a scan has something to find.
    const auto music = directory / "music";
    std::filesystem::create_directory(music);
    {
        std::ofstream track{music / "track.flac", std::ios::binary};
        track << "not really a flac, but a file the walk must visit";
    }
    {
        // And one that is, so the library has a track to answer about.
        std::ifstream input{std::filesystem::path{argv[1]} / "tagged-tone-flac.b64"};
        std::string base64((std::istreambuf_iterator<char>(input)),
                           std::istreambuf_iterator<char>());
        std::erase(base64, '\n');
        const auto decoded = protocol::decode_raw_path(base64);
        require(decoded.has_value(), "the fixture decodes");
        std::ofstream real{music / "real.flac", std::ios::binary};
        real.write(decoded->data(), static_cast<std::streamsize>(decoded->size()));
    }
    adding_and_scanning_a_folder_works(local, "local", music);
    adding_and_scanning_a_folder_works(remote, "remote", music);

    // What melody-pick picked -- a key as the catalogue hands it
    // over, raw -- finds its tracks over the wire, album and track alike.
    {
        require(remote.add_root(music.string()).has_value(), "the folder is added again");
        persistence::LibraryScanProgress progress;
        require(remote.scan({}, progress).has_value(), "and scanned");
        persistence::LibraryQuery albums;
        albums.kind = persistence::LibraryEntryKind::album;
        albums.limit = 10;
        const auto found = remote.query(albums);
        require(found.has_value() && !found->entries.empty(), "the library lists an album");
        const auto album =
            trackknife::cli::picked_tracks(*shared, true, found->entries.front().key);
        require(album.has_value() && !album->empty(),
                "a picked album's raw key finds its tracks: " +
                    (album ? std::string{} : album.error().message));
        persistence::LibraryQuery tracks;
        tracks.kind = persistence::LibraryEntryKind::track;
        tracks.limit = 10;
        const auto listed = remote.query(tracks);
        require(listed.has_value() && !listed->entries.empty(), "the library lists a track");
        const auto track =
            trackknife::cli::picked_tracks(*shared, false, listed->entries.front().key);
        require(track.has_value() && track->size() == 1U,
                "a picked track's raw path finds it: " +
                    (track ? std::string{} : track.error().message));
        require(remote.remove_root(music.string()).has_value(), "the folder is removed");
    }

    history_crosses_with_its_sources(local, "local");
    history_crosses_with_its_sources(remote, "remote");

    shared->close();
    (*server)->stop();
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    std::cout << "remote catalogue: both sides agree\n";
    return EXIT_SUCCESS;
}
