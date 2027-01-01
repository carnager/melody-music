// SPDX-License-Identifier: GPL-3.0-only

#include "test_checks.hpp"
#include "trackknife/engine/artist_images.hpp"
#include "trackknife/engine/job_methods.hpp"
#include "trackknife/engine/job_registry.hpp"
#include "trackknife/engine/local_catalogue.hpp"
#include "trackknife/engine/metadata_services.hpp"
#include "trackknife/engine/remote_catalogue.hpp"
#include "trackknife/engine/remote_file_work.hpp"
#include "trackknife/engine/server.hpp"
#include "trackknife/engine/workspace.hpp"
#include "trackknife/protocol/client.hpp"
#include "trackknife/protocol/dispatch.hpp"
#include "trackknife/protocol/message.hpp"

#include <flacfile.h>
#include <tpropertymap.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace engine = trackknife::engine;
namespace persistence = trackknife::persistence;
namespace protocol = trackknife::protocol;
namespace core = trackknife::core;
using checks::require;

// Minimal valid 1x1 JPEG bytes (magic header + SOI/EOI).
[[nodiscard]] std::string fake_jpeg(const char tag = 'A') {
    std::string bytes;
    bytes.push_back(static_cast<char>(0xFF));
    bytes.push_back(static_cast<char>(0xD8));
    bytes.push_back(static_cast<char>(0xFF));
    bytes.push_back(static_cast<char>(0xE0));
    bytes.push_back(tag);
    bytes.push_back(static_cast<char>(0xFF));
    bytes.push_back(static_cast<char>(0xD9));
    return bytes;
}

[[nodiscard]] std::string fake_png(const char tag = 'P') {
    std::string bytes{"\x89PNG\r\n\x1a\n", 8};
    bytes.push_back(tag);
    return bytes;
}

[[nodiscard]] std::vector<std::uint8_t> to_bytes(const std::string_view data) {
    return {data.begin(), data.end()};
}

struct TempDir {
    std::filesystem::path path;
    explicit TempDir(const std::string& label) {
        const auto unique =
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        path = std::filesystem::temp_directory_path() /
               ("melody-artist-images-" + label + "-" + unique);
        std::filesystem::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

void write_bytes(const std::filesystem::path& path, const std::string& data) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out{path, std::ios::binary | std::ios::trunc};
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    require(out.good(), "wrote test file");
}

std::string fixture_bytes(const std::filesystem::path& path) {
    std::ifstream in{path, std::ios::binary};
    require(in.good(), "opened fixture");
    std::string encoded;
    for (std::string line; std::getline(in, line);) {
        for (const char ch : line) {
            if (ch != '\r' && ch != '\n' && ch != ' ' && ch != '\t') {
                encoded.push_back(ch);
            }
        }
    }
    auto decoded = protocol::decode_raw_path(encoded);
    require(decoded.has_value() && !decoded->empty(), "decoded fixture");
    return *decoded;
}

void write_tagged_flac(const std::filesystem::path& fixture_dir,
                       const std::filesystem::path& target, const std::string& artist,
                       const std::string& album, const std::string& mbid = {}) {
    write_bytes(target, fixture_bytes(fixture_dir / "tagged-tone-flac.b64"));
    TagLib::FLAC::File file{target.c_str()};
    auto properties = file.properties();
    properties.replace("ARTIST", TagLib::String{artist, TagLib::String::UTF8});
    properties.replace("ALBUMARTIST", TagLib::String{artist, TagLib::String::UTF8});
    properties.replace("ALBUM", TagLib::String{album, TagLib::String::UTF8});
    properties.replace("TITLE", TagLib::String{"Track 1", TagLib::String::UTF8});
    if (mbid.empty()) {
        properties.erase("MUSICBRAINZ_ALBUMARTISTID");
        properties.erase("MUSICBRAINZ_ARTISTID");
    } else {
        properties.replace("MUSICBRAINZ_ALBUMARTISTID", TagLib::String{mbid, TagLib::String::UTF8});
    }
    file.setProperties(properties);
    require(file.save(), "saved tagged test flac");
}

void test_artist_folder_detection() {
    const std::vector<std::string> roots{"/srv/music"};
    const auto none_other = [](const std::filesystem::path&) { return false; };
    const auto has_other = [](const std::filesystem::path&) { return true; };

    // Standard Artist/Album/Track layout (multi-album + single-album).
    const auto standard = engine::find_artist_folder(
        {"/srv/music/Testament/1987 The Legacy/01.flac", "/srv/music/Testament/1994 Low/01.flac"},
        roots, none_other);
    require(standard.has_value() && *standard == "/srv/music/Testament",
            "standard Artist/Album layout resolves artist folder");

    // Multi-disc subfolder under an album steps up to the artist folder.
    const auto multidisc =
        engine::find_artist_folder({"/srv/music/Testament/1994 Low/CD1/01.flac",
                                    "/srv/music/Testament/1994 Low/Disc 2/01.flac"},
                                   roots, none_other);
    require(multidisc.has_value() && *multidisc == "/srv/music/Testament",
            "multi-disc subfolders resolve to artist folder");

    // Nested Genre/Artist/Album layout still resolves to the artist folder.
    const auto nested = engine::find_artist_folder({"/srv/music/Metal/Testament/1994 Low/01.flac"},
                                                   roots, none_other);
    require(nested.has_value() && *nested == "/srv/music/Metal/Testament",
            "nested Genre/Artist/Album layout resolves artist folder");

    // Flat library (album directly in music root) has no artist folder.
    const auto flat =
        engine::find_artist_folder({"/srv/music/Testament - Low/01.flac"}, roots, none_other);
    require(!flat.has_value(), "flat layout refuses music root as artist folder");

    // Shared folder (Various Artists / genre folder with multiple artists) is rejected.
    const auto shared =
        engine::find_artist_folder({"/srv/music/Metal/Testament - Low/01.flac"}, roots, has_other);
    require(!shared.has_value(), "shared folder with other artists is rejected");

    // Artist spanning two different parent folders has no single artist folder.
    const auto split = engine::find_artist_folder({"/srv/music/Testament/1987 The Legacy/01.flac",
                                                   "/srv/music/Thrash/Testament/1994 Low/01.flac"},
                                                  roots, none_other);
    require(!split.has_value(), "artist split across folders returns nullopt");
}

void test_image_format_detection() {
    const auto jpg = fake_jpeg();
    const auto png = fake_png();
    const auto detected_jpg = engine::detect_image_format(
        {reinterpret_cast<const std::uint8_t*>(jpg.data()), jpg.size()});
    require(detected_jpg.has_value() && detected_jpg->extension == ".jpg" &&
                detected_jpg->mime == "image/jpeg",
            "JPEG magic detected");

    const auto detected_png = engine::detect_image_format(
        {reinterpret_cast<const std::uint8_t*>(png.data()), png.size()});
    require(detected_png.has_value() && detected_png->extension == ".png" &&
                detected_png->mime == "image/png",
            "PNG magic detected");

    const std::string html = "<html><body>404</body></html>";
    const auto rejected = engine::detect_image_format(
        {reinterpret_cast<const std::uint8_t*>(html.data()), html.size()});
    require(!rejected.has_value(), "HTML payload rejected");

    require(engine::hidden_artist_filename_stem(
                "Testament", "05106775-5d45-4131-aecc-1177f813ba11") == "Testament (05106775)",
            "hidden filename combines artist name and 8-char MBID");
    require(engine::hidden_artist_filename_stem("AC/DC", "05106775-5d45-4131-aecc-1177f813ba11") ==
                "AC_DC (05106775)",
            "unsafe filename characters are sanitized");
    require(engine::hidden_artist_filename_stem("Local Band", "") == "Local Band",
            "artist without MBID uses plain artist name");
    require(engine::hidden_artist_filename_stem("", "05106775-5d45-4131-aecc-1177f813ba11") ==
                "05106775-5d45-4131-aecc-1177f813ba11",
            "MBID without artist name falls back to full MBID");
}

void test_lookup_priority_cache_and_storage() {
    TempDir temp{"lookup"};
    const auto state_dir = temp.path / "state";
    const auto db_path = state_dir / "lists.sqlite";
    const auto music_root = temp.path / "music";
    std::filesystem::create_directories(state_dir);
    std::filesystem::create_directories(music_root);

    engine::LocalCatalogue catalogue{db_path};
    require(catalogue.prepare().has_value(), "catalogue prepared");
    require(catalogue.add_root(music_root.string()).has_value(), "music root added");
    auto workspace = engine::Workspace::open(db_path);
    require(workspace.has_value(), "workspace opened");

    engine::MetadataServices services{db_path, state_dir};

    const std::string mbid = "05106775-5d45-4131-aecc-1177f813ba11";
    const std::string fanart_url =
        "https://webservice.fanart.tv/v3/music/" + mbid + "?api_key=fkey";
    const std::string mb_rels_url =
        "https://musicbrainz.org/ws/2/artist/" + mbid + "?inc=url-rels&fmt=json";
    const std::string discogs_url = "https://api.discogs.com/artists/250001";
    const std::string wikidata_url = "https://www.wikidata.org/wiki/Special:EntityData/Q123.json";
    const std::string wiki_summary_url =
        "https://en.wikipedia.org/api/rest_v1/page/summary/Testament";

    const std::string fanart_img_url = "https://assets.fanart.tv/most.jpg";
    const std::string discogs_img_url = "https://i.discogs.com/primary.jpg";
    const std::string wiki_img_url = "https://upload.wikimedia.org/wiki.png";

    std::map<std::string, engine::ArtistImages::HttpResponse> responses{
        {fanart_url,
         {200,
          R"({"artistthumb":[{"url":"https://assets.fanart.tv/few.jpg","likes":"2"},
                             {"url":"https://assets.fanart.tv/most.jpg","likes":"11"}]})"}},
        {mb_rels_url,
         {200,
          R"({"relations":[
                {"type":"discogs","url":{"resource":"https://www.discogs.com/artist/250001-Testament"}},
                {"type":"wikidata","url":{"resource":"https://www.wikidata.org/wiki/Q123"}}
              ]})"}},
        {discogs_url,
         {200,
          R"({"images":[{"type":"secondary","uri":"https://i.discogs.com/other.jpg"},
                        {"type":"primary","uri":"https://i.discogs.com/primary.jpg"}]})"}},
        {wikidata_url,
         {200, R"({"entities":{"Q123":{"sitelinks":{"enwiki":{"title":"Testament"}}}}})"}},
        {wiki_summary_url,
         {200, R"({"thumbnail":{"source":"https://upload.wikimedia.org/wiki.png"}})"}},
        {fanart_img_url, {200, fake_jpeg('F')}},
        {discogs_img_url, {200, fake_jpeg('D')}},
        {wiki_img_url, {200, fake_png('W')}},
    };
    std::vector<std::string> asked;
    engine::ArtistImages::HttpGetter getter =
        [&](const std::string& url, const std::string&,
            const core::CancellationToken&) -> core::Result<engine::ArtistImages::HttpResponse> {
        asked.push_back(url);
        const auto found = responses.find(url);
        if (found == responses.end()) {
            return engine::ArtistImages::HttpResponse{.status = 404, .body = {}};
        }
        return found->second;
    };

    engine::ArtistImages images{state_dir, services, catalogue, *workspace, getter};

    // 1. Without keys, falls back to Wikipedia and caches on disk.
    auto res1 = images.lookup(
        engine::ArtistImageRequest{.raw_path = {}, .artist = "Testament", .mbid = mbid, .size = 0});
    require(res1.has_value() && res1->source == "wikipedia" && res1->mime == "image/png",
            "without keys resolves Wikipedia thumbnail");
    asked.clear();
    auto res1_cached = images.lookup(
        engine::ArtistImageRequest{.raw_path = {}, .artist = "Testament", .mbid = mbid, .size = 0});
    require(res1_cached.has_value() && res1_cached->source == "cache",
            "second lookup hits engine cache");
    require(asked.empty(), "cached lookup makes no HTTP calls");

    // 2. Setting a Discogs token upgrades to Discogs primary image.
    require(services.set_discogs_token("dtoken").has_value(), "discogs token set");
    auto res2 = images.lookup(
        engine::ArtistImageRequest{.raw_path = {}, .artist = "Testament", .mbid = mbid, .size = 0});
    require(res2.has_value() && res2->source == "discogs" &&
                res2->bytes.size() == fake_jpeg('D').size(),
            "with Discogs token prefers Discogs primary image");

    // 3. Setting a fanart.tv key upgrades to highest-liked fanart.tv photo.
    require(services.set_fanart_key("fkey").has_value(), "fanart key set");
    auto res3 = images.lookup(
        engine::ArtistImageRequest{.raw_path = {}, .artist = "Testament", .mbid = mbid, .size = 0});
    require(res3.has_value() && res3->source == "fanart.tv" &&
                res3->bytes == to_bytes(fake_jpeg('F')),
            "with fanart key prefers highest-liked fanart.tv photo");

    // 4. Hidden library storage writes to `<music_root>/.melody/artists/Testament (05106775).jpg`
    //    and survives clearing `<state_dir>/artist-images/`.
    require(images.set_store_in_library(true).has_value(), "store enabled");
    require(images.set_storage_location(engine::ArtistImageLocation::library_hidden).has_value(),
            "library-hidden chosen");
    // Pass a path inside `music_root` so the music root is known.
    const auto fake_track = music_root / "Testament" / "Low" / "01.flac";
    auto res4 = images.lookup(engine::ArtistImageRequest{
        .raw_path = fake_track.string(), .artist = "Testament", .mbid = mbid, .size = 0});
    require(res4.has_value() && !res4->bytes.empty(), "lookup with library-hidden succeeds");
    const auto hidden_file = music_root / ".melody" / "artists" / "Testament (05106775).jpg";
    require(std::filesystem::exists(hidden_file),
            "saved human-readable disambiguated image in .melody/artists");

    // Wipe engine cache and verify the image is served from `.melody/artists/` with zero network,
    // both by artist+MBID and by MBID alone.
    std::filesystem::remove_all(state_dir / "artist-images");
    asked.clear();
    auto res5 = images.lookup(engine::ArtistImageRequest{
        .raw_path = fake_track.string(), .artist = "Testament", .mbid = mbid, .size = 0});
    require(res5.has_value() && res5->source == "library" && !res5->bytes.empty(),
            "survives cache wipe via .melody/artists");
    auto res5_mbid_only = images.lookup(engine::ArtistImageRequest{
        .raw_path = fake_track.string(), .artist = {}, .mbid = mbid, .size = 0});
    require(res5_mbid_only.has_value() && res5_mbid_only->source == "library" &&
                !res5_mbid_only->bytes.empty(),
            "MBID-only lookup finds `<Artist> (<mbid8>).jpg` in .melody/artists");
    require(asked.empty(), "hidden library file avoids network");

    // Hand-placed plain `<Artist>.png` (case-insensitive) is found without an MBID suffix,
    // and pre-existing `<full-mbid>.png` also keeps working untouched.
    const auto manual_file = music_root / ".melody" / "artists" / "manual band.png";
    write_bytes(manual_file, fake_png('M'));
    asked.clear();
    auto res_manual = images.lookup(engine::ArtistImageRequest{
        .raw_path = fake_track.string(), .artist = "Manual Band", .mbid = {}, .size = 0});
    require(res_manual.has_value() && res_manual->source == "library" &&
                res_manual->bytes == to_bytes(fake_png('M')),
            "hand-placed case-insensitive artist.png is found in .melody/artists");
    require(asked.empty(), "manual hidden file avoids network");

    const auto custom_mbid = "11111111-2222-3333-4444-555555555555";
    const auto custom_hidden =
        music_root / ".melody" / "artists" / (std::string{custom_mbid} + ".png");
    write_bytes(custom_hidden, fake_png('C'));
    asked.clear();
    auto res6 = images.lookup(engine::ArtistImageRequest{
        .raw_path = fake_track.string(), .artist = "Custom", .mbid = custom_mbid, .size = 0});
    require(res6.has_value() && res6->source == "library" && res6->mime == "image/png" &&
                res6->bytes == to_bytes(fake_png('C')),
            "existing legacy full-MBID file is served untouched");
    require(asked.empty(), "existing hidden file avoids network");

    // 5. Protocol round-trip through Server + RemoteFileWork (`metadata_services.set`/`status`
    //    and `artist.image` job).
    protocol::Dispatcher dispatcher;
    const auto socket_path = temp.path / "engine.sock";
    auto server = engine::Server::listen(socket_path, dispatcher);
    require(server.has_value(), "test server listening");
    engine::JobRegistry jobs{(*server)->sink(),
                             [srv = server->get()](const protocol::Event& everyone,
                                                   const std::uint64_t recipient,
                                                   const protocol::Event& for_recipient) {
                                 srv->publish_addressed(everyone, recipient, for_recipient);
                             }};
    engine::JobCatalog job_catalogue;
    engine::register_metadata_service_methods(dispatcher, services, &images);
    engine::register_artist_image_jobs(job_catalogue, images);
    engine::register_job_methods(dispatcher, jobs, job_catalogue);
    (*server)->start();

    protocol::Endpoint endpoint{};
    endpoint.socket = socket_path;
    engine::RemoteFileWork remote{endpoint};
    require(remote.set_fanart_key("fkey2").has_value(), "remote set_fanart_key");
    require(services.fanart_key() == "fkey2", "fanart key persisted on engine");
    require(remote.set_artist_images(true, true, "artist-folder").has_value(),
            "remote set_artist_images");
    require(images.store_in_library() &&
                images.storage_location() == engine::ArtistImageLocation::artist_folder,
            "artist image storage persisted on engine");

    auto remote_img = remote.artist_image(fake_track.string(), "Testament", mbid);
    require(remote_img.has_value() && !remote_img->empty(),
            "remote artist.image job returns bytes");

    (*server)->stop();
}

void test_cached_lookup_indexed_mbid_and_fetch_missing(const std::filesystem::path& fixture_dir) {
    TempDir temp{"library-avatars"};
    const auto state_dir = temp.path / "state";
    const auto db_path = state_dir / "lists.sqlite";
    const auto music_root = temp.path / "music";
    std::filesystem::create_directories(state_dir);
    std::filesystem::create_directories(music_root);

    const std::string tagged_mbid = "05106775-5d45-4131-aecc-1177f813ba11";
    // Artist 1: has local artist.jpg in its folder.
    write_tagged_flac(fixture_dir, music_root / "Local Hero" / "Debut" / "01.flac", "Local Hero",
                      "Debut");
    write_bytes(music_root / "Local Hero" / "artist.jpg", fake_jpeg('L'));
    // Artist 2: has MUSICBRAINZ_ALBUMARTISTID tagged, no local file yet.
    write_tagged_flac(fixture_dir, music_root / "Testament" / "Low" / "01.flac", "Testament", "Low",
                      tagged_mbid);
    // Artist 3: no MBID, no image anywhere.
    write_tagged_flac(fixture_dir, music_root / "Unknown Band" / "Demo" / "01.flac", "Unknown Band",
                      "Demo");

    engine::LocalCatalogue catalogue{db_path};
    require(catalogue.prepare().has_value(), "catalogue prepared");
    require(catalogue.add_root(music_root.string()).has_value(), "music root added");
    persistence::LibraryScanProgress scan_progress;
    require(catalogue.scan({}, scan_progress).has_value(), "library scanned");

    auto workspace = engine::Workspace::open(db_path);
    require(workspace.has_value(), "workspace opened");
    engine::MetadataServices services{db_path, state_dir};
    require(services.set_fanart_key("fkey").has_value(), "fanart key set");

    const std::string fanart_url =
        "https://webservice.fanart.tv/v3/music/" + tagged_mbid + "?api_key=fkey";
    const std::string fanart_img_url = "https://assets.fanart.tv/testament.jpg";
    bool serve_unknown = false;
    const std::string unknown_mbid = "22222222-3333-4444-5555-666666666666";
    const std::string unknown_mb_search =
        "https://musicbrainz.org/ws/2/artist/?fmt=json&limit=3&query="
        "artist%3A%22Unknown%20Band%22";
    const std::string unknown_fanart_url =
        "https://webservice.fanart.tv/v3/music/" + unknown_mbid + "?api_key=fkey";
    const std::string unknown_img_url = "https://assets.fanart.tv/unknown.jpg";

    std::mutex mu;
    std::vector<std::string> asked;
    engine::ArtistImages::HttpGetter getter =
        [&](const std::string& url, const std::string&,
            const core::CancellationToken&) -> core::Result<engine::ArtistImages::HttpResponse> {
        {
            const std::lock_guard lock{mu};
            asked.push_back(url);
        }
        if (url == fanart_url) {
            return engine::ArtistImages::HttpResponse{
                200,
                R"({"artistthumb":[{"url":"https://assets.fanart.tv/testament.jpg","likes":"5"}]})"};
        }
        if (url == fanart_img_url) {
            return engine::ArtistImages::HttpResponse{200, fake_jpeg('T')};
        }
        if (serve_unknown && url == unknown_mb_search) {
            return engine::ArtistImages::HttpResponse{
                200,
                R"({"artists":[{"id":"22222222-3333-4444-5555-666666666666","name":"Unknown Band","score":100}]})"};
        }
        if (serve_unknown && url == unknown_fanart_url) {
            return engine::ArtistImages::HttpResponse{
                200,
                R"({"artistthumb":[{"url":"https://assets.fanart.tv/unknown.jpg","likes":"3"}]})"};
        }
        if (serve_unknown && url == unknown_img_url) {
            return engine::ArtistImages::HttpResponse{200, fake_jpeg('U')};
        }
        return engine::ArtistImages::HttpResponse{404, {}};
    };

    std::vector<std::string> changed_artists;
    protocol::Dispatcher dispatcher;
    const auto socket_path = temp.path / "engine.sock";
    auto server = engine::Server::listen(socket_path, dispatcher);
    require(server.has_value(), "server listening");
    engine::ArtistImages images{
        state_dir, services, catalogue, *workspace, getter, [&](const protocol::Event& event) {
            if (event.name == "artist_image.changed") {
                const std::lock_guard lock{mu};
                changed_artists.push_back(event.data.value("artist", std::string{}));
            }
            (*server)->sink()(event);
        }};
    engine::JobRegistry jobs{(*server)->sink(),
                             [srv = server->get()](const protocol::Event& everyone,
                                                   const std::uint64_t recipient,
                                                   const protocol::Event& for_recipient) {
                                 srv->publish_addressed(everyone, recipient, for_recipient);
                             }};
    engine::JobCatalog job_catalogue;
    engine::register_artist_image_methods(dispatcher, images);
    engine::register_artist_image_jobs(job_catalogue, images);
    engine::register_job_methods(dispatcher, jobs, job_catalogue);
    (*server)->start();

    auto client = protocol::Client::connect(socket_path);
    require(client.has_value(), "connected test client");
    std::shared_ptr<protocol::Client> shared = std::move(*client);
    engine::RemoteCatalogue remote{shared};

    // 1. Local/cached lookup returns local artist.jpg and empty for uncached
    //    artists, with zero HTTP calls.
    auto local_art = remote.artist_artwork("Local Hero");
    require(local_art.has_value() && *local_art == to_bytes(fake_jpeg('L')),
            "catalogue.artist_artwork returns local artist.jpg");
    auto missing_art = remote.artist_artwork("Testament");
    require(missing_art.has_value() && missing_art->empty(),
            "catalogue.artist_artwork returns empty for uncached artist");
    require(asked.empty(), "catalogue.artist_artwork makes zero HTTP requests");

    // 2. The engine fetches what is missing by itself: it skips Local Hero,
    //    asks fanart.tv directly for Testament using its indexed
    //    MUSICBRAINZ_ALBUMARTISTID (no MusicBrainz search), and remembers that
    //    Unknown Band has none.
    images.start_fetching(std::chrono::milliseconds{0});
    auto batch = remote.artist_image_fetch();
    for (int wait = 0; wait < 500 && batch && (batch->running || batch->total == 0U); ++wait) {
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
        batch = remote.artist_image_fetch();
    }
    require(batch && !batch->running, "the fetch came to its end");
    require(batch->total == 3U && batch->done == 3U && batch->fetched == 1U,
            "the counts of the fetch match");
    require(std::ranges::any_of(asked, [&](const std::string& url) { return url == fanart_url; }),
            "fanart.tv queried directly from indexed MBID");
    require(std::ranges::none_of(
                asked,
                [](const std::string& url) { return url.find("Testament") != std::string::npos; }),
            "MusicBrainz text search skipped when MBID is indexed");
    require(std::ranges::contains(changed_artists, std::string{"Testament"}),
            "artist_image.changed emitted for newly fetched artist");

    // 3. Cached lookup now serves Testament with zero HTTP requests, even if
    //    the configured metadata service keys change afterwards.
    asked.clear();
    require(services.set_fanart_key("").has_value(), "cleared fanart key");
    auto cached_art = remote.artist_artwork("Testament");
    require(cached_art.has_value() && *cached_art == to_bytes(fake_jpeg('T')),
            "catalogue.artist_artwork serves cached photo across source-flag changes");
    require(asked.empty(), "cached lookup makes zero HTTP requests");

    // 4. Explicit force=true retries a previously negatively-cached artist.
    require(services.set_fanart_key("fkey").has_value(), "restored fanart key");
    serve_unknown = true;
    auto retried = remote.fetch_artist_image("Unknown Band", /*force=*/true);
    require(retried.has_value() && *retried, "force fetch_artist_image retries negative cache");
    auto unknown_art = remote.artist_artwork("Unknown Band");
    require(unknown_art.has_value() && *unknown_art == to_bytes(fake_jpeg('U')),
            "retried artist is now served by catalogue.artist_artwork");

    // A client uploads bytes, including when a library photo already exists.
    protocol::Endpoint endpoint{};
    endpoint.socket = socket_path;
    engine::RemoteFileWork work{endpoint};
    const auto picked = temp.path / "replacement.png";
    write_bytes(picked, fixture_bytes(fixture_dir / "cover-64-png.b64"));
    const auto bytes = engine::read_picked_artist_image(picked.string());
    require(bytes && work.set_artist_image("Local Hero", *bytes), "uploaded a local photo");
    std::filesystem::remove(picked);
    {
        const std::lock_guard lock{mu};
        require(!changed_artists.empty() && changed_artists.back() == "Local Hero",
                "custom photo announced to the library");
        asked.clear();
    }
    const auto chosen = remote.artist_artwork("Local Hero");
    require(chosen && !chosen->empty() && *chosen != *local_art, "custom photo wins");
    require(work.artist_image({}, "Local Hero", tagged_mbid) == chosen,
            "About sees the same photo with an online artist ID");
    require(!work.set_artist_image("Local Hero", to_bytes(fake_png())), "truncated photo rejected");
    require(!work.set_artist_image("Local Hero", std::span<const std::uint8_t>{}),
            "empty upload is not a reset");
    require(!job_catalogue.build("artist.set_image", protocol::Json{{"artist", "Local Hero"}}),
            "missing image is not a reset");
    require(!job_catalogue.build("artist.set_image",
                                 protocol::Json{{"artist", "Local Hero"}, {"image", "!!!!"}}),
            "invalid base64 rejected");
    engine::ArtistImages reopened{state_dir, services, catalogue, *workspace, getter};
    const auto persisted = reopened.lookup_cached({.artist = "local hero"});
    require(persisted && persisted->source == "custom" && persisted->bytes == *chosen,
            "the independent copy survives failed replacements and reopening");
    require(work.set_artist_image("Local Hero", std::nullopt).has_value(), "reset custom photo");
    require(remote.artist_artwork("Local Hero") == local_art, "original artist.jpg untouched");
    require(asked.empty(), "custom photo and reset made no network requests");

    (*server)->stop();
}

// Fetching is the engine's own: stopped in the middle it goes on when it starts
// again, and an artist asked about is not asked about again -- only one new in
// the library is, or one a service did not answer for.
void test_missing_photos_are_fetched_unasked(const std::filesystem::path& fixture_dir) {
    TempDir temp{"fetches-unasked"};
    const auto state_dir = temp.path / "state";
    const auto db_path = state_dir / "lists.sqlite";
    const auto music_root = temp.path / "music";
    std::filesystem::create_directories(state_dir);
    engine::LocalCatalogue catalogue{db_path};
    require(catalogue.prepare().has_value(), "catalogue prepared");
    std::filesystem::create_directories(music_root);
    require(catalogue.add_root(music_root.string()).has_value(), "music root added");
    const auto add = [&](const std::string& artist) {
        write_tagged_flac(fixture_dir, music_root / artist / "Debut" / "01.flac", artist, "Debut");
        persistence::LibraryScanProgress scan_progress;
        require(catalogue.scan({}, scan_progress).has_value(), "library scanned");
    };
    add("Alpha");
    add("Beta");
    add("Gamma");
    auto workspace = engine::Workspace::open(db_path);
    require(workspace.has_value(), "workspace opened");
    engine::MetadataServices services{db_path, state_dir};

    // Nobody has a photo. Beta's lookup hangs until it is told to stop, and
    // no service answers for Epsilon.
    std::mutex mutex;
    std::set<std::string> asked;
    std::atomic<bool> hang{true};
    const auto was_asked = [&](const std::string& artist) {
        const std::lock_guard guard{mutex};
        return asked.contains(artist);
    };
    const engine::ArtistImages::HttpGetter getter = [&](const std::string& url, const std::string&,
                                                        const core::CancellationToken& token)
        -> core::Result<engine::ArtistImages::HttpResponse> {
        for (const std::string artist : {"Alpha", "Beta", "Gamma", "Delta", "Epsilon", "Zeta"}) {
            if (url.contains(artist)) {
                const std::lock_guard guard{mutex};
                asked.insert(artist);
            }
        }
        if (hang && url.contains("Beta")) {
            while (!token.is_cancellation_requested()) {
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
            }
            return core::fail(core::ErrorCode::cancelled, "stopped");
        }
        return engine::ArtistImages::HttpResponse{url.contains("Epsilon") ? 500 : 404, {}};
    };
    const auto until = [](const auto& met) {
        for (int wait = 0; wait < 500 && !met(); ++wait) {
            std::this_thread::sleep_for(std::chrono::milliseconds{10});
        }
        return met();
    };
    const auto forget = [&] {
        const std::lock_guard guard{mutex};
        asked.clear();
    };
    constexpr std::chrono::milliseconds at_once{0};
    {
        engine::ArtistImages images{state_dir, services, catalogue, *workspace, getter};
        images.start_fetching(at_once);
        require(until([&] { return was_asked("Beta"); }), "at the second artist");
    }
    hang = false;
    forget();
    {
        engine::ArtistImages images{state_dir, services, catalogue, *workspace, getter};
        images.start_fetching(at_once);
        require(until([&] { return was_asked("Gamma"); }), "gone on with after a restart");
        require(was_asked("Beta") && !was_asked("Alpha"), "from where it was");
        require(until([&] { return !images.fetch_state().running; }), "to its end");
    }
    // Nothing of the artists is left but what the engine remembers.
    std::filesystem::remove_all(state_dir / "artist-images");
    forget();
    engine::ArtistImages images{state_dir, services, catalogue, *workspace, getter};
    images.start_fetching(at_once);
    add("Delta");
    images.look_again();
    require(until([&] { return was_asked("Delta"); }), "a new artist is asked about");
    add("Epsilon");
    images.look_again();
    require(until([&] { return was_asked("Epsilon") && !images.fetch_state().running; }),
            "the next one too");
    require(!was_asked("Alpha") && !was_asked("Beta") && !was_asked("Gamma"),
            "those known are left alone");

    // Turned off, and on again.
    require(images.set_fetches_missing(false).has_value(), "turned off");
    std::filesystem::remove_all(state_dir / "artist-images");
    forget();
    add("Zeta");
    images.look_again();
    std::this_thread::sleep_for(std::chrono::milliseconds{100});
    require(!was_asked("Zeta"), "nothing is fetched while it is off");
    require(
        !engine::ArtistImages(state_dir, services, catalogue, *workspace, getter).fetches_missing(),
        "off is remembered");
    require(images.set_fetches_missing(true).has_value(), "turned on");
    require(until([&] { return was_asked("Zeta"); }), "and is again once it is on");
    require(was_asked("Epsilon"), "one no service answered for is not taken to have none");
    require(!was_asked("Delta"), "one without a photo is");
}

} // namespace

int main(int argc, char** argv) {
    test_artist_folder_detection();
    test_image_format_detection();
    test_lookup_priority_cache_and_storage();
    require(argc >= 2, "audio fixture directory argument required");
    test_cached_lookup_indexed_mbid_and_fetch_missing(std::filesystem::path{argv[1]});
    test_missing_photos_are_fetched_unasked(std::filesystem::path{argv[1]});
    std::cout << "artist-images tests passed\n";
    return 0;
}
