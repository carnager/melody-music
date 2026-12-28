// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/sending.hpp"

#include "trackknife/core/local_sources.hpp"
#include "trackknife/core/sha256.hpp"
#include "trackknife/engine/file_work_wire.hpp"
#include "trackknife/protocol/client.hpp"
#include "trackknife/protocol/message.hpp"

#include <curl/curl.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace trackknife::engine {
namespace {

using protocol::Json;

struct Item {
    std::string path;
    std::string target;
};

// One file being read and sent: its bytes hashed as they go.
struct Upload {
    int descriptor{-1};
    core::Sha256 hash;
    std::int64_t sent{0};
    const core::CancellationToken* cancellation{nullptr};
    std::function<void(std::int64_t)> moved;
    bool unreadable{false};
};

std::size_t read_upload(char* into, const std::size_t size, const std::size_t count, void* user) {
    auto* upload = static_cast<Upload*>(user);
    while (true) {
        const auto got = ::read(upload->descriptor, into, size * count);
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got < 0) {
            upload->unreadable = true;
            return CURL_READFUNC_ABORT;
        }
        upload->hash.update(std::string_view{into, static_cast<std::size_t>(got)});
        upload->sent += got;
        if (upload->moved) {
            upload->moved(got);
        }
        return static_cast<std::size_t>(got);
    }
}

int stop_upload(void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return static_cast<Upload*>(user)->cancellation->is_cancellation_requested() ? 1 : 0;
}

std::size_t ignore_answer(char*, const std::size_t size, const std::size_t count, void*) {
    return size * count;
}

// One file into the other engine's library: announced, sent, taken. Its
// revision there.
[[nodiscard]] core::Result<core::LocalSourceRevision>
send_one(protocol::Client& there, const std::string& host, const Item& item,
         const core::CancellationToken& cancellation,
         const std::function<void(std::int64_t)>& moved) {
    const auto descriptor = ::open(item.path.c_str(), O_RDONLY | O_CLOEXEC);
    if (descriptor < 0) {
        return core::fail(core::ErrorCode::io,
                          "could not read " + core::display_raw_path(item.path) + ": " +
                              std::error_code{errno, std::generic_category()}.message());
    }
    const std::unique_ptr<int, void (*)(const int*)> closing{new int{descriptor},
                                                             [](const int* open) {
                                                                 ::close(*open);
                                                                 delete open;
                                                             }};
    struct stat status{};
    if (::fstat(descriptor, &status) != 0 || !S_ISREG(status.st_mode)) {
        return core::fail(core::ErrorCode::io,
                          core::display_raw_path(item.path) + " is not a file");
    }
    auto ticket = there.call("files.receive_ticket",
                             Json{{"path", protocol::encode_raw_path(item.target)},
                                  {"size", static_cast<std::int64_t>(status.st_size)}});
    if (!ticket) {
        return std::unexpected(std::move(ticket.error()));
    }
    if (!ticket->contains("id") || !ticket->at("id").is_string() || !ticket->contains("port") ||
        !ticket->at("port").is_number_integer()) {
        return core::fail(core::ErrorCode::backend, "an unexpected answer");
    }
    const auto id = ticket->at("id").get<std::string>();
    const auto url = "http://" + (host.find(':') != std::string::npos ? "[" + host + "]" : host) +
                     ":" + std::to_string(ticket->at("port").get<int>()) + "/receive?id=" + id;

    Upload upload{.descriptor = descriptor,
                  .hash = {},
                  .sent = 0,
                  .cancellation = &cancellation,
                  .moved = moved,
                  .unreadable = false};
    const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl{curl_easy_init(),
                                                                   curl_easy_cleanup};
    if (!curl) {
        return core::fail(core::ErrorCode::backend, "curl did not start");
    }
    curl_slist* headers = curl_slist_append(nullptr, "Expect:");
    const std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> header_list{
        headers, curl_slist_free_all};
    curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, "http");
    curl_easy_setopt(curl.get(), CURLOPT_UPLOAD, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_INFILESIZE_LARGE, static_cast<curl_off_t>(status.st_size));
    curl_easy_setopt(curl.get(), CURLOPT_READFUNCTION, read_upload);
    curl_easy_setopt(curl.get(), CURLOPT_READDATA, &upload);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, ignore_answer);
    curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, header_list.get());
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, 10'000L);
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, stop_upload);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &upload);
    const auto performed = curl_easy_perform(curl.get());
    long answer = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &answer);
    if (cancellation.is_cancellation_requested()) {
        return core::fail(core::ErrorCode::cancelled, "sending was cancelled");
    }
    if (upload.unreadable) {
        return core::fail(core::ErrorCode::io,
                          "could not read " + core::display_raw_path(item.path));
    }
    if (performed != CURLE_OK || answer != 204) {
        return core::fail(core::ErrorCode::io,
                          performed != CURLE_OK
                              ? std::string{"could not send it: "} + curl_easy_strerror(performed)
                              : "the other engine did not take it (HTTP " + std::to_string(answer) +
                                    ")");
    }
    if (upload.sent != status.st_size) {
        return core::fail(core::ErrorCode::io,
                          core::display_raw_path(item.path) + " changed while it was sent");
    }
    auto taken = there.call("files.receive", Json{{"id", id}, {"sha256", upload.hash.hex()}});
    if (!taken) {
        return std::unexpected(std::move(taken.error()));
    }
    const auto revision = taken->find("revision");
    if (revision == taken->end()) {
        return core::fail(core::ErrorCode::backend, "an unexpected answer");
    }
    return wire::decode_revision(*revision);
}

[[nodiscard]] core::Result<std::vector<Item>> items_of(const Json& params) {
    const auto files = params.find("files");
    if (files == params.end() || !files->is_array() || files->empty()) {
        return core::fail(core::ErrorCode::invalid_argument, "files are required");
    }
    std::vector<Item> items;
    for (const auto& file : *files) {
        auto path = file.is_object() && file.contains("path") && file.at("path").is_string()
                        ? protocol::decode_raw_path(file.at("path").get<std::string>())
                        : core::Result<std::string>{std::unexpected(core::Error{})};
        auto target = file.is_object() && file.contains("target") && file.at("target").is_string()
                          ? protocol::decode_raw_path(file.at("target").get<std::string>())
                          : core::Result<std::string>{std::unexpected(core::Error{})};
        if (!path || !target) {
            return core::fail(core::ErrorCode::invalid_argument,
                              "each file has an encoded path and target");
        }
        items.push_back(Item{.path = std::move(*path), .target = std::move(*target)});
    }
    return items;
}

[[nodiscard]] bool within(const std::filesystem::path& path, const std::filesystem::path& folder) {
    const auto relative = path.lexically_normal().lexically_relative(folder.lexically_normal());
    return !relative.empty() && *relative.begin() != ".." && relative != ".";
}

} // namespace

void register_send_jobs(JobCatalog& jobs) {
    jobs.on("files.send", [](const Json& params) -> core::Result<JobRegistry::Work> {
        auto items = items_of(params);
        if (!items) {
            return std::unexpected(std::move(items.error()));
        }
        auto endpoint = protocol::Endpoint::parse(params.value("address", std::string{}),
                                                  params.value("password", std::string{}));
        if (!endpoint) {
            return core::fail(core::ErrorCode::invalid_argument,
                              "the engine's address is required");
        }
        return [items = std::move(*items),
                endpoint = std::move(*endpoint)](const core::CancellationToken& cancellation,
                                                 const JobRegistry::Reporter& report) -> Json {
            std::int64_t total = 0;
            for (const auto& item : items) {
                struct stat status{};
                if (::stat(item.path.c_str(), &status) == 0) {
                    total += status.st_size;
                }
            }
            auto there = protocol::Client::connect(endpoint);
            if (!there) {
                return Json{{"error", wire::encode(there.error())}};
            }
            const auto host = endpoint.host.empty() ? std::string{"127.0.0.1"} : endpoint.host;
            std::int64_t moved = 0;
            auto last = std::chrono::steady_clock::time_point{};
            const auto count = [&](const std::int64_t bytes) {
                moved += bytes;
                const auto now = std::chrono::steady_clock::now();
                if (now - last >= std::chrono::milliseconds{200}) {
                    last = now;
                    report(Json{{"completed", moved}, {"total", total}});
                }
            };
            auto sent = Json::array();
            auto failed = Json::array();
            for (const auto& item : items) {
                if (cancellation.is_cancellation_requested()) {
                    failed.push_back(Json{{"path", protocol::encode_raw_path(item.path)},
                                          {"reason", "sending was cancelled"}});
                    continue;
                }
                auto revision = send_one(**there, host, item, cancellation, count);
                if (!revision) {
                    failed.push_back(
                        Json{{"path", protocol::encode_raw_path(item.path)},
                             {"reason", protocol::displayable_text(revision.error().message)}});
                    continue;
                }
                sent.push_back(Json{{"path", protocol::encode_raw_path(item.path)},
                                    {"target", protocol::encode_raw_path(item.target)},
                                    {"revision", wire::encode(*revision)}});
            }
            report(Json{{"completed", moved}, {"total", total}});
            return Json{{"result", Json{{"sent", std::move(sent)}, {"failed", std::move(failed)}}}};
        };
    });
}

void register_outbox_methods(protocol::Dispatcher& dispatcher, std::filesystem::path outbox,
                             std::function<void(const std::vector<std::string>&)> released) {
    dispatcher.on("files.outbox", [outbox](const Json& params) -> core::Result<Json> {
        std::error_code error;
        std::filesystem::create_directories(outbox, error);
        // And the folders asked for in it, each a name of its own.
        for (const auto& folder : params.value("folders", Json::array())) {
            const auto name = folder.is_string() ? folder.get<std::string>() : std::string{};
            if (name.empty() || name == "." || name == ".." ||
                name.find('/') != std::string::npos) {
                return core::fail(core::ErrorCode::invalid_argument,
                                  "a folder in the outbox is a name");
            }
            if (!error) {
                std::filesystem::create_directory(outbox / name, error);
            }
        }
        if (error) {
            return core::fail(core::ErrorCode::io, "could not make the outbox: " + error.message());
        }
        return Json{{"path", protocol::encode_raw_path(outbox.string())}};
    });
    dispatcher.on(
        "files.release_sent",
        [outbox, released = std::move(released)](const Json& params) -> core::Result<Json> {
            const auto paths = params.find("paths");
            if (paths == params.end() || !paths->is_array()) {
                return core::fail(core::ErrorCode::invalid_argument, "paths are required");
            }
            std::vector<std::string> gone;
            for (const auto& encoded : *paths) {
                auto raw = encoded.is_string()
                               ? protocol::decode_raw_path(encoded.get<std::string>())
                               : core::Result<std::string>{std::unexpected(core::Error{})};
                // Only what is in the outbox: nothing else is this one's to remove.
                if (!raw || !within(*raw, outbox)) {
                    continue;
                }
                std::error_code ignored;
                std::filesystem::remove(*raw, ignored);
                if (!ignored) {
                    gone.push_back(*raw);
                }
                // The folders it leaves empty go, but not the outbox's own,
                // made for files on their way (files.outbox).
                for (auto folder = std::filesystem::path{*raw}.parent_path();
                     within(folder, outbox) && folder.parent_path() != outbox;
                     folder = folder.parent_path()) {
                    if (!std::filesystem::remove(folder, ignored)) {
                        break;
                    }
                }
            }
            if (!gone.empty()) {
                released(gone);
            }
            return Json::object();
        });
}

} // namespace trackknife::engine
