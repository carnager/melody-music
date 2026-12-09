// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/local_sources.hpp"
#include "trackknife/core/result.hpp"
#include "trackknife/protocol/dispatch.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace trackknife::engine {

class Catalogue;

// Files another engine sends into this one's library (`files.send` there):
// the way a file on one machine reaches another's library, with no folder
// shared between them.
//
// Each is announced first -- where in the library it goes, how large it is
// -- and gets an id. Its bytes then come over the stream port,
//
//   PUT /receive?id=ID
//
// into a hidden file beside where it goes. Last it is taken: checked against
// the digest its sender read, renamed into place without replacing anything,
// and indexed. Until then nothing in the library has changed; what is not
// taken within the hour, or when the engine stops, is removed again.
class Receptions final {
  public:
    explicit Receptions(Catalogue& catalogue);
    Receptions(const Receptions&) = delete;
    Receptions(Receptions&&) = delete;
    Receptions& operator=(const Receptions&) = delete;
    Receptions& operator=(Receptions&&) = delete;
    ~Receptions();

    // An id for a file of `size` bytes going to `target`: in one of the
    // library's folders, and nothing there yet.
    [[nodiscard]] core::Result<std::string> announce(const std::string& target, std::int64_t size);

    // The body of a PUT: up to `most` bytes into `into`, how many were read,
    // 0 at its end and below 0 when the connection failed.
    using Read = std::function<std::int64_t(char* into, std::size_t most)>;
    [[nodiscard]] core::Result<void> write(std::string_view query, std::int64_t length,
                                           const Read& read);

    // The file announced as `id`, put where it goes once its bytes are
    // those its sender read. Its revision there, to remove it by.
    [[nodiscard]] core::Result<core::LocalSourceRevision> take(const std::string& id,
                                                               const std::string& sha256);

    // A file taken, removed again -- the sender's undo -- unless it has
    // changed since.
    [[nodiscard]] core::Result<void> remove(const std::string& raw_path,
                                            const core::LocalSourceRevision& revision);

  private:
    struct Pending {
        std::string target;
        std::filesystem::path part;
        std::int64_t size{0};
        std::chrono::steady_clock::time_point expires;
        // Folders made for it, the outermost first: removed again, when
        // empty, if it is not taken.
        std::vector<std::filesystem::path> made;
        std::string digest;
        bool writing{false};
    };

    // Lets go of what has waited too long; under the lock.
    void expire();
    static void abandon(const Pending& pending);
    [[nodiscard]] bool in_library(const std::string& raw_path) const;

    Catalogue& catalogue_;
    std::mutex mutex_;
    std::map<std::string, Pending> pending_;
};

// files.receive_ticket {path, size} -> {id, port}
// files.receive {id, sha256} -> {path, revision}
// files.unreceive {path, revision} -> {}
void register_reception_methods(protocol::Dispatcher& dispatcher, Receptions& receptions,
                                std::uint16_t port);

} // namespace trackknife::engine
