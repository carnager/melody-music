// SPDX-License-Identifier: GPL-3.0-only
//
// A file sent from one engine into another's library: announced, its bytes
// over the stream port, taken once they are the bytes read -- and nothing in
// the library touched by one that is refused, or by one taken back.

#include "test_checks.hpp"
#include "trackknife/core/sha256.hpp"
#include "trackknife/core/stable_id.hpp"
#include "trackknife/engine/file_work_wire.hpp"
#include "trackknife/engine/job_methods.hpp"
#include "trackknife/engine/local_catalogue.hpp"
#include "trackknife/engine/receptions.hpp"
#include "trackknife/engine/sending.hpp"
#include "trackknife/engine/server.hpp"
#include "trackknife/engine/stream_server.hpp"
#include "trackknife/protocol/message.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <string>

namespace {

namespace core = trackknife::core;
namespace engine = trackknife::engine;
namespace protocol = trackknife::protocol;

using checks::require;
using protocol::Json;

[[nodiscard]] std::string read(const std::filesystem::path& path) {
    std::ifstream input{path, std::ios::binary};
    return {std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
}

void write(const std::filesystem::path& path, const std::string& bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream{path, std::ios::binary} << bytes;
}

// In parts as in one: the digest a sender and a receiver each work out as
// the bytes pass.
void aDigestInPartsIsTheDigestWhole() {
    std::mt19937 random{7U};
    for (const std::size_t size : {0U, 1U, 55U, 56U, 63U, 64U, 65U, 127U, 128U, 1000U, 200'000U}) {
        std::string bytes(size, '\0');
        for (auto& byte : bytes) {
            byte = static_cast<char>(random() & 0xFFU);
        }
        core::Sha256 parts;
        for (std::size_t at = 0; at < size;) {
            const auto length = std::min<std::size_t>(size - at, 1U + (random() % 97U));
            parts.update(std::string_view{bytes}.substr(at, length));
            at += length;
        }
        require(parts.hex() == core::sha256_hex(bytes), "the digest in parts is the digest whole");
    }
    require(core::sha256_hex("abc") ==
                "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            "and the digest it always was");
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: sending_test <fixture-dir>");
    aDigestInPartsIsTheDigestWhole();

    const auto directory =
        std::filesystem::weakly_canonical(std::filesystem::temp_directory_path()) /
        ("tk-sending-" + core::StableId::random().to_string().substr(0, 8));
    const auto library = directory / "library";
    const auto here = directory / "here";
    std::filesystem::create_directories(library);
    std::string base64 = read(std::filesystem::path{argv[1]} / "rich-metadata-long-flac.b64");
    std::erase(base64, '\n');
    const auto decoded = protocol::decode_raw_path(base64);
    require(decoded.has_value(), "the fixture decodes");
    const auto& song = *decoded;
    write(here / "Song.flac", song);
    write(here / "Other.flac", "another file");

    // The engine holding the library: its stream port takes what is sent.
    engine::LocalCatalogue catalogue{directory / "library.sqlite3"};
    require(catalogue.prepare().has_value() && catalogue.add_root(library.string()).has_value(),
            "a library");
    engine::Receptions receptions{catalogue};
    auto streams = engine::StreamServer::listen(
        "127.0.0.1", 0, [](std::string_view) -> core::Result<std::string> {
            return std::unexpected(core::Error{
                .code = core::ErrorCode::not_found, .message = "nothing", .context = {}});
        });
    require(streams.has_value(), "the stream port opens");
    (*streams)->on_receive([&receptions](const std::string_view query, const std::int64_t length,
                                         const engine::StreamServer::Body& body) {
        return receptions.write(query, length, body);
    });
    (*streams)->start();
    protocol::Dispatcher dispatcher;
    engine::register_reception_methods(dispatcher, receptions, (*streams)->port());
    auto server = engine::Server::listen_tcp("127.0.0.1", 0, dispatcher, "secret");
    require(server.has_value(), "the library's engine listens");
    (*server)->start();
    const auto address = "127.0.0.1:" + std::to_string((*server)->port());

    // The engine sending: its job, run as the registry would.
    engine::JobCatalog jobs;
    engine::register_send_jobs(jobs);
    const auto send =
        [&](const std::vector<std::pair<std::filesystem::path, std::filesystem::path>>& files,
            const std::string& password = "secret") {
            auto listed = Json::array();
            for (const auto& [path, target] : files) {
                listed.push_back(Json{{"path", protocol::encode_raw_path(path.string())},
                                      {"target", protocol::encode_raw_path(target.string())}});
            }
            auto work = jobs.build(
                "files.send",
                Json{{"address", address}, {"password", password}, {"files", std::move(listed)}});
            require(work.has_value(), "the job starts");
            return (*work)(core::CancellationToken{}, [](const Json&) {});
        };

    // Sent into a folder of its library that is not there yet: whole, the
    // one here still here, and indexed there.
    const auto target = library / "Artist" / "Album" / "01 Song.flac";
    auto outcome = send({{here / "Song.flac", target}});
    require(outcome.contains("result"), "sending finishes");
    auto sent = outcome["result"]["sent"];
    require(sent.size() == 1U && outcome["result"]["failed"].empty(), "the file is sent");
    require(read(target) == song, "its bytes are those read here");
    require(read(here / "Song.flac") == song, "and what was sent is still here");
    const auto revision = engine::wire::decode_revision(sent[0]["revision"]);
    require(revision.has_value() &&
                *revision == *core::observe_local_source_revision(target.string()),
            "its revision there is given back");
    require(catalogue.cached_tracks({target.string()})
                    .value_or(std::vector<trackknife::persistence::LibraryTrackSnapshot>{})
                    .size() == 1U,
            "and the library has it");
    for (const auto& entry : std::filesystem::directory_iterator{target.parent_path()}) {
        require(entry.path() == target, "nothing else is left beside it");
    }

    // Nothing is replaced, nothing goes outside the library's folders, and
    // the password is the library's own.
    outcome = send({{here / "Other.flac", target}});
    require(outcome["result"]["sent"].empty() && outcome["result"]["failed"].size() == 1U,
            "a file already there is not replaced");
    require(read(target) == song, "and stays as it was");
    outcome = send({{here / "Other.flac", directory / "elsewhere.flac"}});
    require(outcome["result"]["failed"].size() == 1U &&
                !std::filesystem::exists(directory / "elsewhere.flac"),
            "nothing is sent outside the library");
    outcome = send({{here / "Other.flac", library / "New" / "Other.flac"}}, "wrong");
    require(outcome.contains("error") && !std::filesystem::exists(library / "New"),
            "nor with the wrong password");

    // Bytes that are not those read are not taken: the hidden file and the
    // folders made for it go again.
    {
        const auto spoiled = library / "Spoiled" / "Track.flac";
        auto id = receptions.announce(spoiled.string(), 4);
        require(id.has_value(), "announced");
        std::string bytes{"abcd"};
        std::size_t at = 0;
        require(receptions
                    .write("id=" + *id, 4,
                           [&bytes, &at](char* into, const std::size_t most) {
                               const auto count = std::min(most, bytes.size() - at);
                               std::copy_n(bytes.data() + at, count, into);
                               at += count;
                               return static_cast<std::int64_t>(count);
                           })
                    .has_value(),
                "its bytes arrive");
        require(!receptions.take(*id, core::sha256_hex("abce")).has_value(),
                "taken against another digest, it is refused");
        require(!std::filesystem::exists(library / "Spoiled"), "and nothing of it is left");
    }

    // Taken back -- the sender's undo -- unless it changed since.
    require(receptions.remove(target.string(), *revision).has_value(), "the file is taken back");
    require(!std::filesystem::exists(library / "Artist"), "with the folders it left empty");
    require(catalogue.cached_tracks({target.string()})
                .value_or(std::vector<trackknife::persistence::LibraryTrackSnapshot>{})
                .empty(),
            "and the library no longer has it");
    outcome = send({{here / "Song.flac", target}});
    const auto again = engine::wire::decode_revision(outcome["result"]["sent"][0]["revision"]);
    require(again.has_value(), "sent again");
    write(target, "changed there since");
    require(!receptions.remove(target.string(), *again).has_value(),
            "one changed since is not taken back");
    require(read(target) == "changed there since", "and stays");

    // The outbox gives up only what is in it.
    {
        protocol::Dispatcher sender;
        const auto outbox = directory / "outbox";
        std::vector<std::string> gone;
        engine::register_outbox_methods(
            sender, outbox, [&gone](const std::vector<std::string>& paths) { gone = paths; });
        const auto where = sender.dispatch(protocol::Request{
            .id = 1, .method = "files.outbox", .params = Json{{"folders", {"send-1"}}}});
        require(where.result.has_value() &&
                    protocol::decode_raw_path(where.result->at("path").get<std::string>()) ==
                        outbox.string(),
                "the outbox is named");
        require(std::filesystem::is_directory(outbox / "send-1"), "with the folders asked for");
        for (const auto* bad : {"..", "a/b", ""}) {
            require(!sender
                         .dispatch(protocol::Request{
                             .id = 1, .method = "files.outbox", .params = Json{{"folders", {bad}}}})
                         .result.has_value(),
                    "a folder in the outbox is only a name");
        }
        write(outbox / "send-1" / "Album" / "Song.flac", "waiting");
        const auto released = sender.dispatch(protocol::Request{
            .id = 2,
            .method = "files.release_sent",
            .params =
                Json{{"paths",
                      Json::array({protocol::encode_raw_path(
                                       (outbox / "send-1" / "Album" / "Song.flac").string()),
                                   protocol::encode_raw_path((here / "Song.flac").string())})}}});
        require(released.result.has_value(), "what was sent is let go");
        require(!std::filesystem::exists(outbox / "send-1" / "Album") &&
                    std::filesystem::is_directory(outbox / "send-1"),
                "the outbox's copy goes, with its folders, but not the outbox's own");
        require(std::filesystem::exists(here / "Song.flac"), "and nothing outside it");
        require(gone == std::vector{(outbox / "send-1" / "Album" / "Song.flac").string()},
                "and what went is told");
    }

    (*server)->stop();
    (*streams)->stop();
    std::filesystem::remove_all(directory);
    std::cout << "sending: ok\n";
    return EXIT_SUCCESS;
}
