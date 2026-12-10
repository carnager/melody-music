// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/cancellation.hpp"
#include "trackknife/core/result.hpp"
#include "trackknife/engine/convert_wire.hpp"
#include "trackknife/engine/metadata_services.hpp"
#include "trackknife/engine/replaygain_round.hpp"
#include "trackknife/lists/m3u8.hpp"
#include "trackknife/loudness/scan.hpp"
#include "trackknife/metadata/local_reader.hpp"
#include "trackknife/metadata/write_plan.hpp"
#include "trackknife/operations/artwork_apply.hpp"
#include "trackknife/operations/file_publication_apply.hpp"
#include "trackknife/operations/metadata_apply.hpp"
#include "trackknife/operations/preparation_plan.hpp"
#include "trackknife/operations/undo.hpp"
#include "trackknife/persistence/list_types.hpp"
#include "trackknife/persistence/saved_presets.hpp"
#include "trackknife/protocol/client.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace trackknife::engine {

// A file's best audio stream, as the tagger's technical panel shows it.
struct FileTechnicals {
    std::string codec;
    int sample_rate{0};
    int bits{0};
    int channels{0};
    std::int64_t bit_rate{0};
    std::int64_t duration_ms{-1};

    friend bool operator==(const FileTechnicals&, const FileTechnicals&) = default;
};

// This process's reading of it: formats::probe_local_media.
[[nodiscard]] core::Result<FileTechnicals>
probe_local_technicals(const std::string& raw_path, const core::CancellationToken& cancellation);

// The file tools' reads, measurements and writes, done by the
// engine that holds the files. The tools keep their own code and their own
// screens; this gives them the same three things they use locally -- a way
// to read files, a loudness scanner, a plan applier -- that go to the engine
// instead. Paths are the engine's.
//
// Its own connection, made on first use and again after it drops, so a scan
// never waits behind playback. Safe to use from several worker threads; every
// call blocks, so none may run on a UI thread.
// The most one loudness.scan or metadata.apply job carries, in bytes of JSON:
// half the engine's line limit. A larger one goes as several jobs -- a scan
// with each album whole in one.
inline constexpr std::size_t remote_job_bytes = 512U * 1024U;

// Files and folders opened on an engine's machine, as list items
// -- a CUE sheet's tracks with their ranges, any other file bare -- and how
// many of the paths could not be opened.
struct OpenedFiles {
    std::vector<persistence::EngineListItem> items;
    std::size_t unopened{0};
    bool truncated{false};
};

class RemoteFileWork final {
  public:
    explicit RemoteFileWork(protocol::Endpoint endpoint);
    RemoteFileWork(const RemoteFileWork&) = delete;
    RemoteFileWork& operator=(const RemoteFileWork&) = delete;
    ~RemoteFileWork();

    // read: the file's tags as the engine reads them. revision: a file's
    // revision there -- one with no tags to read, a CUE sheet.
    [[nodiscard]] metadata::MetadataFileAccess access();

    [[nodiscard]] core::Result<loudness::LoudnessScanResult>
    scan(std::span<const loudness::LoudnessScanItem> items,
         const loudness::LoudnessScanOptions& options,
         const loudness::LoudnessScanProgressCallback& progress,
         const core::CancellationToken& cancellation);

    // files.open: what these paths offer a list, walked and read there.
    [[nodiscard]] core::Result<OpenedFiles> open_paths(const std::vector<std::string>& raw_paths);
    // playlists.read: a playlist file's entries, read there.
    [[nodiscard]] core::Result<std::vector<lists::PlaylistEntry>>
    read_playlist(const std::string& raw_path);
    // media.probe: the file's technicals as the engine's decoder sees them.
    [[nodiscard]] core::Result<FileTechnicals> probe(const std::string& raw_path,
                                                     const core::CancellationToken& cancellation);

    // `keep_undo` keeps the files the write replaces, for a
    // tagger to undo it while it is open; without, they go at once.
    [[nodiscard]] core::Result<operations::MetadataApplyResult>
    apply(const metadata::MetadataWritePlan& plan,
          const operations::MetadataApplyProgressCallback& progress,
          const core::CancellationToken& cancellation, bool keep_undo = false);

    // A whole ReplayGain round, done there (replaygain.apply).
    [[nodiscard]] core::Result<ReplayGainRound>
    replaygain(const ReplayGainRequest& request, const ReplayGainReport& report,
               const core::CancellationToken& cancellation);

    // Stage 4, artwork: the planner's reads (artwork.inventory, image_file,
    // image_bytes, destination), an image handed over to be written from
    // (artwork.stage), and a reviewed artwork plan written (artwork.apply).
    [[nodiscard]] operations::ArtworkFileAccess artwork_access();
    [[nodiscard]] core::Result<metadata::ArtworkImageFile>
    stage(std::span<const unsigned char> bytes);
    [[nodiscard]] core::Result<operations::ArtworkApplyResult>
    artwork_apply(const metadata::ArtworkWritePlan& plan,
                  const operations::ArtworkApplyProgressCallback& progress,
                  const core::CancellationToken& cancellation, bool keep_undo = false);

    // Stage 5, moves and renames: a path plan built here, looked at on the
    // engine's filesystem (paths.preflight), and a reviewed preparation --
    // tags, paths, or both -- published there (preparation.apply).
    [[nodiscard]] core::Result<operations::OutputPathPreflight>
    preflight(const operations::OutputPathPlan& plan, const core::CancellationToken& cancellation);
    [[nodiscard]] core::Result<operations::FilePublicationApplyResult>
    publish(const operations::PreparationPlan& plan,
            const operations::FilePublicationApplyProgressCallback& progress,
            const core::CancellationToken& cancellation, bool keep_undo = false);

    // Writes undone there (operations.undo), newest first as given.
    [[nodiscard]] core::Result<std::vector<operations::UndoOutcome>>
    undo(std::span<const operations::UndoRequest> requests,
         const operations::UndoProgressCallback& progress,
         const core::CancellationToken& cancellation);
    // The undo copies of those writes let go of (backups.release),
    // when the tagger that kept them closes.
    [[nodiscard]] core::Result<void>
    release_undo_copies(std::span<const operations::UndoRequest> requests);

    // These files converted by the engine with `preset`, each
    // beside the file it is made from (convert.apply {beside}); `report`
    // hears how many of how many are done.
    using ConvertReport = std::function<void(std::size_t completed, std::size_t total)>;
    [[nodiscard]] core::Result<ConvertedFiles>
    convert_beside(const std::vector<std::string>& raw_paths, const convert::EncoderPreset& preset,
                   const ConvertReport& report, const core::CancellationToken& cancellation);
    // Stage 6: a library file as it is, fetched into `to` on this computer
    // (streams.ticket, then the stream port) -- what the converter reads
    // when it cannot reach the engine's files itself.
    [[nodiscard]] core::Result<void> download_original(const std::string& raw_path,
                                                       const std::filesystem::path& to,
                                                       const core::CancellationToken& cancellation);

    // Files of this engine's sent into the library of the engine at
    // `address` (files.send): each to its target there. What was sent is
    // still here. `report` hears how many bytes of how many have gone.
    struct SendFile final {
        std::string raw_path;
        std::string target;
    };
    struct SentFile final {
        std::string raw_path;
        std::string target;
        core::LocalSourceRevision revision;
    };
    struct SendFailure final {
        std::string raw_path;
        std::string reason;
    };
    struct Sent final {
        std::vector<SentFile> sent;
        std::vector<SendFailure> failed;
    };
    using SendReport = std::function<void(std::int64_t completed, std::int64_t total)>;
    [[nodiscard]] core::Result<Sent> send(const std::vector<SendFile>& files,
                                          const std::string& address, const std::string& password,
                                          const SendReport& report,
                                          const core::CancellationToken& cancellation);
    // Where the tagger moves files on their way to another engine
    // (files.outbox), with `folders` made in it; and letting go of those
    // sent (files.release_sent).
    [[nodiscard]] core::Result<std::string> outbox(const std::vector<std::string>& folders = {});
    [[nodiscard]] core::Result<void> release_sent(const std::vector<std::string>& raw_paths);
    // A file this engine received, removed again unless it changed since
    // (files.unreceive): undoing a send.
    [[nodiscard]] core::Result<void> unreceive(const std::string& raw_path,
                                               const core::LocalSourceRevision& revision);

    // The tagger's lookups, made by the engine (musicbrainz.fetch,
    // acoustid.fingerprint, acoustid.lookup): the bytes a service answered.
    [[nodiscard]] core::Result<std::string> fetch(const std::string& url,
                                                  const core::CancellationToken& cancellation);
    [[nodiscard]] core::Result<MetadataServices::Fingerprint>
    fingerprint(const std::string& raw_path, const core::CancellationToken& cancellation);
    [[nodiscard]] core::Result<std::string>
    acoustid_lookup(const MetadataServices::Fingerprint& fingerprint,
                    const core::CancellationToken& cancellation);
    // Hands the engine the AcoustID key it looks up with; empty forgets it.
    [[nodiscard]] core::Result<void> set_acoustid_key(const std::string& key);
    // The Discogs token the engine sends Discogs (empty: forgotten).
    [[nodiscard]] core::Result<void> set_discogs_token(const std::string& token);
    // The fanart.tv API key for artist-photo lookups (empty: forgotten).
    [[nodiscard]] core::Result<void> set_fanart_key(const std::string& key);
    // Whether fetched artist images are also saved into the music library,
    // and where ("artist-folder" or "library-hidden").
    [[nodiscard]] core::Result<void> set_artist_image_storage(bool store,
                                                              const std::string& location);
    // Resolves an artist image on the engine (local artist folder, hidden
    // library folder, cache, or on-demand network lookup). Empty bytes when
    // no photo was found.
    [[nodiscard]] core::Result<std::vector<std::uint8_t>>
    artist_image(const std::string& raw_path, const std::string& artist, const std::string& mbid,
                 int size = 0, const core::CancellationToken& cancellation = {});
    // Stage 2: whether the engine also writes track ratings into the files,
    // and the scale other players' plain RATING tags are read on ("off",
    // "5", "10", "100").
    [[nodiscard]] core::Result<void> set_rating_tags(bool write_tags);
    [[nodiscard]] core::Result<void> set_rating_scale(const std::string& scale);
    // The tag ratings are copied into; empty for none.
    [[nodiscard]] core::Result<void> set_rating_backup_tag(const std::string& tag);
    // Where the engine keeps undo copies (backups.location):
    // "engine", "folder" or "beside", the folder when one was chosen, and
    // the folder they are kept in (empty: beside each file).
    // Which of these files are not there, on the engine's machine
    // (files.missing), asked in parts.
    [[nodiscard]] core::Result<std::vector<std::string>>
    missing(const std::vector<std::string>& paths);
    // Where files seen at a path and revision are now, by the
    // engine's move journal (catalogue.resolve_moves), asked in parts: one
    // answer each, empty for a file it did not move.
    struct Moved {
        std::string raw_path;
        core::LocalSourceRevision revision;
    };
    [[nodiscard]] core::Result<std::vector<std::optional<Moved>>>
    resolve_moves(const std::vector<std::pair<std::string, core::LocalSourceRevision>>& sources);
    // The engine's playlist folder (playlists.folder): the one it
    // uses, the default -- Playlists in its first music folder -- the one
    // chosen (empty: the default), and how new files name their tracks:
    // "root", "playlist" or "absolute".
    struct PlaylistFolder {
        std::string folder;
        std::string default_folder;
        std::string chosen;
        std::string style;
    };
    [[nodiscard]] core::Result<PlaylistFolder> playlist_folder();
    // Another folder -- empty, the default -- or style, as given.
    [[nodiscard]] core::Result<PlaylistFolder>
    set_playlist_folder(const std::optional<std::string>& folder,
                        const std::optional<std::string>& style);
    struct BackupLocation {
        std::string place;
        std::string folder;
        std::string kept_in;
    };
    [[nodiscard]] core::Result<BackupLocation> backup_location();
    // Kept there from now on, and every undo copy there is moved there.
    [[nodiscard]] core::Result<BackupLocation> set_backup_location(const std::string& place,
                                                                   const std::string& folder);

    // This engine's own move destinations, and folders.list for choosing one
    // on its machine.
    [[nodiscard]] core::Result<std::vector<persistence::SavedDestinationProfile>> destinations();
    [[nodiscard]] core::Result<void>
    save_destination(const persistence::SavedDestinationProfile& destination);
    [[nodiscard]] core::Result<void> remove_destination(const core::StableId& id);
    struct FolderListing {
        std::string path;
        std::optional<std::string> parent;
        std::vector<std::string> folders;
        // Of `folders`, those that are links to a folder (asked for).
        std::vector<std::string> linked;
        // Where browsing starts: the engine's home and its music folders.
        std::string home;
        std::vector<std::string> roots;
    };
    // `path` empty: where the engine starts, its home. `links`: folders that
    // are links too -- for browsing, not for a move's destination.
    [[nodiscard]] core::Result<FolderListing> folders(const std::string& path, bool links = false);
    // A new folder `name` in `path` (folders.make): its path.
    [[nodiscard]] core::Result<std::string> make_folder(const std::string& path,
                                                        const std::string& name);

    // metadata.interrupted: what the engine recovered at startup and what it
    // could not.
    [[nodiscard]] core::Result<protocol::Json> interrupted();

    // Whether the engine has answered: asked until it does, then remembered.
    [[nodiscard]] bool reached();

    // The most one scan or apply job carries (remote_job_bytes unless told).
    void limitJobs(std::size_t bytes) noexcept { job_bytes_ = bytes; }

  private:
    [[nodiscard]] core::Result<std::shared_ptr<protocol::Client>> client();
    // Files read a batch to a request, in order, one result each.
    [[nodiscard]] core::Result<std::vector<core::Result<metadata::LocalMetadataRead>>>
    read_many(const std::vector<std::string>& raw_paths,
              const core::CancellationToken& cancellation);
    [[nodiscard]] core::Result<protocol::Json>
    read_one(const std::string& raw_path, const core::CancellationToken& cancellation);

    protocol::Endpoint endpoint_;
    std::size_t job_bytes_{remote_job_bytes};
    std::mutex mutex_;
    std::shared_ptr<protocol::Client> client_;
    bool reached_{false};
};

} // namespace trackknife::engine
