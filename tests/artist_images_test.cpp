// SPDX-License-Identifier: GPL-3.0-only

#include "test_checks.hpp"
#include "trackknife/engine/artist_images.hpp"
#include "trackknife/engine/catalogue.hpp"
#include "trackknife/engine/job_methods.hpp"
#include "trackknife/engine/job_registry.hpp"
#include "trackknife/engine/metadata_services.hpp"
#include "trackknife/engine/remote_file_work.hpp"
#include "trackknife/engine/server.hpp"
#include "trackknife/engine/workspace.hpp"
#include "trackknife/protocol/dispatch.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {

namespace engine = trackknife::engine;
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
    require(remote.set_artist_image_storage(true, "artist-folder").has_value(),
            "remote set_artist_image_storage");
    require(images.store_in_library() &&
                images.storage_location() == engine::ArtistImageLocation::artist_folder,
            "artist image storage persisted on engine");

    auto remote_img = remote.artist_image(fake_track.string(), "Testament", mbid);
    require(remote_img.has_value() && !remote_img->empty(),
            "remote artist.image job returns bytes");

    (*server)->stop();
}

} // namespace

int main() {
    test_artist_folder_detection();
    test_image_format_detection();
    test_lookup_priority_cache_and_storage();
    std::cout << "artist-images tests passed\n";
    return 0;
}
