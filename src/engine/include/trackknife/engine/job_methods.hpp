// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/engine/file_work_methods.hpp"
#include "trackknife/engine/job_registry.hpp"
#include "trackknife/operations/left_folders.hpp"
#include "trackknife/protocol/dispatch.hpp"

#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>

namespace trackknife::engine {

class LocalCatalogue;

// What a client may ask to be run as a job. A factory validates the submitted
// parameters and returns the work, so a bad request fails at submit time with
// a useful error rather than starting a job that immediately gives up.
class JobCatalog final {
  public:
    using Factory = std::function<core::Result<JobRegistry::Work>(const protocol::Json& params)>;

    void on(std::string name, Factory factory);
    [[nodiscard]] bool knows(std::string_view name) const;
    [[nodiscard]] core::Result<JobRegistry::Work> build(std::string_view name,
                                                        const protocol::Json& params) const;

  private:
    std::map<std::string, Factory, std::less<>> factories_;
};

// Binds job.submit and job.cancel. The registry and catalogue must outlive the
// dispatcher.
void register_job_methods(protocol::Dispatcher& dispatcher, JobRegistry& registry,
                          const JobCatalog& catalogue);

// Registers catalogue.scan, the first real job: long, mutating, cancellable
// and progress-reporting.
// Takes a LocalCatalogue, not the interface: scanning is a local act by
// definition -- an engine scans the files it can see, and a client asking a
// remote engine to scan is submitting a job to that engine, not proxying one.
void register_catalogue_jobs(JobCatalog& jobs, LocalCatalogue& catalogue);

// File work in the engine.
//
// loudness.scan measures what the ReplayGain tools ask for -- {items,
// options} as file_work_wire encodes them -- on the engine's own bounded
// pool, reporting each finished item, and finishes with {result} or {error}.
// It reads files and writes nothing.
//
// metadata.apply writes a reviewed plan -- {plan} -- journaled in the
// engine's database (`database`), each written file refreshed in its library
// in the same commit, reporting each file; it finishes with {result} or
// {error}. A plan with blocking issues is refused at submit: what was
// previewed must be clean. Files outside the library are written too.
//
// artwork.apply {plan} writes a reviewed artwork plan the same way: embedded
// pictures and folder images, journaled and refreshed. Its images are ones
// the engine holds -- its own files, or ones staged (artwork.stage).
//
// Stage 5, moves and renames. paths.preflight {plan} looks at the engine's
// filesystem for a path plan the client built -- which files move how,
// whose target is taken -- and finishes with {result} (the preflight) or
// {error}; it writes nothing. preparation.apply {plan} publishes a reviewed
// preparation (tags, paths, or both), journaled like metadata.apply; every
// file moved is followed by `follow` in the same commit, and it finishes
// with {result} or {error}. The folders left empty are removed
// (operations/left_folders.hpp), but never one of `kept`. A plan that is not
// ready is refused at submit.
//
// replaygain.apply is one whole ReplayGain round, for every
// client: the tracks read -- whole files, streams, subsongs, ranges, CUE
// sheets' tracks -- grouped into albums, measured, and the gains written
// into tags, CUE sheet or sidecar, journaled like metadata.apply; or, with
// preview, only the album groups. Its request and result are
// replaygain_round.hpp's; it reports {phase: reading|measuring|writing,
// completed, total}.
using KeptFoldersReader = std::function<core::Result<operations::KeptFolders>()>;
void register_file_work_jobs(JobCatalog& jobs, std::filesystem::path database,
                             LocalCatalogue& catalogue, MoveFollower follow,
                             KeptFoldersReader kept);

class Workspace;

// Conversion, here where the files are, with the converter the window uses:
//   convert.presets {} -> {presets: [{id, name, extension, available,
//     detail}]}: what this engine's FFmpeg can make.
//   The convert.apply job {paths: [encoded raw path of a file or folder],
//     to: encoded raw path, layout?: {name?, directory, basename},
//     preset?: id (opus-192),
//     gain?: none|track|album, artwork?: bool (true), dry_run?: bool}: the
//     files, and the audio files in the folders, converted beneath `to` --
//     named by the layout the request carries, else kept in their
//     place below the music folder they are in -- tags and cover carried and
//     verified; one there already is passed over. It reports {completed,
//     total} and finishes with {result: {files: [{source, target,
//     converted, error}], passed, problems: [message]}} -- `converted` false
//     on a dry run -- or {error}. With `held`, an id, in place of `to` and
//     `layout`, it takes `tracks` (encode_convert_track) in place of `paths`:
//     each into a file kept for the client, all of them or none.
// `directory` is where conversions a client holds are kept until it puts them
// in place.
void register_convert_methods(protocol::Dispatcher& dispatcher,
                              const std::filesystem::path& directory);
void register_convert_jobs(JobCatalog& jobs, LocalCatalogue& catalogue,
                           const std::filesystem::path& directory);

} // namespace trackknife::engine
