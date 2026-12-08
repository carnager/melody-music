// SPDX-License-Identifier: GPL-3.0-only
#include "trackknife/core/posix.hpp"

#include "trackknife/protocol/client.hpp"

#include "trackknife/protocol/dispatch.hpp"

#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fstream>
#include <system_error>
#include <utility>

namespace trackknife::protocol {
namespace {

[[nodiscard]] core::Error transport_error(std::string message) {
    return core::Error{
        .code = core::ErrorCode::io,
        .message = std::move(message),
        .context = {
            {.key = "errno", .value = std::error_code{errno, std::generic_category()}.message()}}};
}

} // namespace

Client::Client(const int descriptor, const Liveness liveness)
    : descriptor_(descriptor), liveness_(liveness) {}

Client::~Client() { close(); }

core::Result<std::unique_ptr<Client>> Client::connect(const std::filesystem::path& socket_path) {
    auto descriptor =
        open_connection(Endpoint{.socket = socket_path, .host = {}, .port = 0, .token = {}});
    if (!descriptor) {
        return std::unexpected(std::move(descriptor.error()));
    }
    return adopt(*descriptor);
}

std::unique_ptr<Client> Client::adopt(const int descriptor) {
    return adopt(descriptor, Liveness{});
}

std::unique_ptr<Client> Client::adopt(const int descriptor, const Liveness liveness) {
    std::unique_ptr<Client> client{new Client{descriptor, liveness}};
    client->reader_ = std::thread{[raw = client.get()] { raw->read_loop(); }};
    return client;
}

namespace {

// How long reaching an engine over TCP may take. On a home network or a
// WireGuard tunnel it is milliseconds; left to the kernel, a host that is
// switched off -- the NAS -- holds a connect for about two minutes of SYN
// retries, and whoever asked waits that long.
constexpr std::chrono::milliseconds connect_timeout{5'000};
// Outcomes of jobs finished before anyone here waited on them, kept for
// run_job: as many as can be on their way at once, and more.
constexpr std::size_t max_finished_early = 64U;

// connect(), but giving up after connect_timeout. The socket is left
// blocking, as the rest of the client expects.
[[nodiscard]] bool connect_within(const int descriptor, const sockaddr* address,
                                  const socklen_t length) {
    const auto flags = ::fcntl(descriptor, F_GETFL);
    if (flags < 0 || ::fcntl(descriptor, F_SETFL, flags | O_NONBLOCK) < 0) {
        return ::connect(descriptor, address, length) == 0;
    }
    bool connected = ::connect(descriptor, address, length) == 0;
    auto failure = connected ? 0 : errno;
    if (!connected && errno == EINPROGRESS) {
        failure = ETIMEDOUT;
        const auto deadline = std::chrono::steady_clock::now() + connect_timeout;
        pollfd watched{.fd = descriptor, .events = POLLOUT, .revents = 0};
        while (true) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now());
            if (left.count() <= 0) {
                break;
            }
            const auto ready = ::poll(&watched, 1, static_cast<int>(left.count()));
            if (ready < 0 && errno == EINTR) {
                continue;
            }
            if (ready > 0) {
                int error = 0;
                socklen_t size = sizeof(error);
                connected = ::getsockopt(descriptor, SOL_SOCKET, SO_ERROR, &error, &size) == 0 &&
                            error == 0;
                failure = error;
            }
            break;
        }
    }
    static_cast<void>(::fcntl(descriptor, F_SETFL, flags));
    // Why not, for the caller to say: refused, no route, timed out.
    errno = connected ? 0 : failure;
    return connected;
}

} // namespace

core::Result<std::string> read_password_file(const std::filesystem::path& path) {
    std::ifstream file{path};
    if (!file) {
        return std::unexpected(transport_error("cannot read " + path.string()));
    }
    std::string password;
    std::getline(file, password);
    while (!password.empty() && (password.back() == '\r' || password.back() == ' ')) {
        password.pop_back();
    }
    if (password.empty()) {
        return std::unexpected(core::Error{.code = core::ErrorCode::invalid_argument,
                                           .message = "no password in " + path.string(),
                                           .context = {}});
    }
    return password;
}

core::Result<int> open_connection(const Endpoint& endpoint) {
    if (!endpoint.tcp()) {
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        const auto text = endpoint.socket.string();
        if (text.size() + 1U > sizeof(address.sun_path)) {
            return std::unexpected(core::Error{.code = core::ErrorCode::invalid_argument,
                                               .message = "socket path is too long",
                                               .context = {{.key = "path", .value = text}}});
        }
        std::memcpy(address.sun_path, text.c_str(), text.size() + 1U);
        const auto descriptor = core::socket_cloexec(AF_UNIX, SOCK_STREAM, 0);
        if (descriptor < 0) {
            return std::unexpected(transport_error("could not create a socket"));
        }
        if (::connect(descriptor, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) <
            0) {
            auto error = transport_error("could not reach the engine");
            ::close(descriptor);
            return std::unexpected(std::move(error));
        }
        return descriptor;
    }
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICSERV;
    addrinfo* found = nullptr;
    const auto service = std::to_string(endpoint.port);
    if (const auto resolved = ::getaddrinfo(endpoint.host.c_str(), service.c_str(), &hints, &found);
        resolved != 0) {
        return std::unexpected(
            core::Error{.code = core::ErrorCode::io,
                        .message = "could not resolve the engine's address",
                        .context = {{.key = "host", .value = endpoint.host},
                                    {.key = "reason", .value = ::gai_strerror(resolved)}}});
    }
    int descriptor = -1;
    int failure = 0;
    for (auto* candidate = found; candidate != nullptr; candidate = candidate->ai_next) {
        descriptor = core::socket_cloexec(
            candidate->ai_family, candidate->ai_socktype | SOCK_CLOEXEC, candidate->ai_protocol);
        if (descriptor < 0) {
            continue;
        }
        if (connect_within(descriptor, candidate->ai_addr, candidate->ai_addrlen)) {
            break;
        }
        failure = errno;
        ::close(descriptor);
        descriptor = -1;
    }
    ::freeaddrinfo(found);
    if (descriptor < 0) {
        // The reason in the message itself: it is what the library panel
        // shows, and "could not reach" alone does not say where to look.
        errno = failure;
        return std::unexpected(transport_error(
            failure == 0 ? std::string{"could not reach the engine"}
                         : "could not reach the engine (" +
                               std::error_code{failure, std::generic_category()}.message() + ")"));
    }
    return descriptor;
}

std::optional<Endpoint> Endpoint::parse(std::string_view text, std::string token) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) {
        text.remove_suffix(1);
    }
    if (text.empty()) {
        return std::nullopt;
    }
    constexpr std::string_view scheme{"tcp://"};
    const bool explicit_tcp = text.starts_with(scheme);
    if (explicit_tcp) {
        text.remove_prefix(scheme.size());
    }
    if (!explicit_tcp && text.find('/') != std::string_view::npos) {
        Endpoint endpoint;
        endpoint.socket = std::filesystem::path{std::string{text}};
        return endpoint;
    }
    const auto colon = text.rfind(':');
    if (colon == std::string_view::npos || colon + 1U >= text.size()) {
        return std::nullopt;
    }
    auto host = text.substr(0, colon);
    // [::1]:6601 -- the brackets are the URL spelling, not part of the address.
    if (host.size() >= 2U && host.front() == '[' && host.back() == ']') {
        host = host.substr(1, host.size() - 2U);
    }
    unsigned port = 0;
    for (const auto digit : text.substr(colon + 1U)) {
        if (digit < '0' || digit > '9') {
            return std::nullopt;
        }
        port = port * 10U + static_cast<unsigned>(digit - '0');
        if (port > 65535U) {
            return std::nullopt;
        }
    }
    if (port == 0U || host.empty()) {
        return std::nullopt;
    }
    Endpoint endpoint;
    endpoint.host = std::string{host};
    endpoint.port = static_cast<std::uint16_t>(port);
    endpoint.token = std::move(token);
    return endpoint;
}

std::string Endpoint::describe() const {
    if (!tcp()) {
        return socket.string();
    }
    const bool literal_v6 = host.find(':') != std::string::npos;
    return (literal_v6 ? "[" + host + "]" : host) + ":" + std::to_string(port);
}

core::Result<std::unique_ptr<Client>> Client::connect(const Endpoint& endpoint) {
    if (!endpoint.tcp()) {
        return connect(endpoint.socket);
    }
    // Every engine on TCP wants a password, so without one there is
    // no point connecting, and saying so beats the unauthorized answer to
    // whatever the caller asks first.
    if (endpoint.token.empty()) {
        return std::unexpected(
            core::Error{.code = core::ErrorCode::unauthorized,
                        .message = "an engine on the network needs its password",
                        .context = {{.key = "engine", .value = endpoint.describe()}}});
    }
    auto opened = open_connection(endpoint);
    if (!opened) {
        return std::unexpected(std::move(opened.error()));
    }
    const auto descriptor = *opened;

    std::unique_ptr<Client> client{new Client{descriptor, network_liveness}};
    client->reader_ = std::thread{[raw = client.get()] { raw->read_loop(); }};
    // First, before anything a caller does: until this succeeds the engine
    // refuses every other request, and a caller should learn that here rather
    // than from whichever call it happens to make first.
    auto admitted = client->call("session.authenticate", Json{{"password", endpoint.token}});
    if (!admitted) {
        return std::unexpected(std::move(admitted.error()));
    }
    return client;
}

void Client::on_event(EventHandler handler) {
    const std::lock_guard guard{handler_mutex_};
    handler_ = std::move(handler);
}

void Client::on_closed(std::function<void()> handler) {
    const std::lock_guard guard{handler_mutex_};
    closed_handler_ = std::move(handler);
}

bool Client::connected() const noexcept { return open_.load(); }

void Client::close() {
    if (closed_.exchange(true)) {
        return;
    }
    open_.store(false);
    if (descriptor_ >= 0) {
        // Half-closing wakes the reader without the descriptor being pulled
        // out from under it.
        ::shutdown(descriptor_, SHUT_RDWR);
    }
    if (reader_.joinable()) {
        reader_.join();
    }
    if (descriptor_ >= 0) {
        ::close(descriptor_);
        descriptor_ = -1;
    }
    fail_everything("the connection was closed");
}

void Client::fail_everything(const std::string& reason) {
    const std::lock_guard guard{mutex_};
    failure_ = reason;
    for (auto& [id, slot] : pending_) {
        slot->abandoned = true;
    }
    for (auto& [job_id, job] : jobs_) {
        job->abandoned = true;
    }
    arrived_.notify_all();
}

core::Result<void> Client::write_line(const std::string& line) {
    if (!open_.load()) {
        return std::unexpected(core::Error{
            .code = core::ErrorCode::io, .message = "the connection is closed", .context = {}});
    }
    auto payload = line;
    payload.push_back('\n');
    const std::lock_guard guard{write_mutex_};
    std::size_t written = 0;
    while (written < payload.size()) {
        const auto sent =
            ::send(descriptor_, payload.data() + written, payload.size() - written, MSG_NOSIGNAL);
        if (sent < 0) {
            if (errno == EINTR) {
                continue;
            }
            return std::unexpected(transport_error("could not send to the engine"));
        }
        written += static_cast<std::size_t>(sent);
    }
    return {};
}

void Client::read_loop() {
    std::string pending;
    // Where the search for the end of the line got to: an answer can be
    // megabytes, and searching it from its start again with every read made
    // reading it quadratic.
    std::size_t searched = 0;
    std::array<char, 65536> buffer{};
    auto heard = std::chrono::steady_clock::now();
    std::optional<std::chrono::steady_clock::time_point> asked;
    while (open_.load()) {
        if (liveness_.enabled() && !await_readable(heard, asked)) {
            // Silent past the ping's patience: gone, whatever the socket
            // says. Shut down so a writer stuck sending to it is let go too.
            ::shutdown(descriptor_, SHUT_RDWR);
            break;
        }
        const auto received = ::recv(descriptor_, buffer.data(), buffer.size(), 0);
        if (received < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (received == 0) {
            break;
        }
        // Anything at all -- an answer, an event -- shows the engine is there.
        heard = std::chrono::steady_clock::now();
        asked.reset();
        pending.append(buffer.data(), static_cast<std::size_t>(received));

        std::size_t start = 0;
        while (true) {
            const auto newline = pending.find('\n', std::max(start, searched));
            if (newline == std::string::npos) {
                searched = pending.size();
                break;
            }
            auto line = pending.substr(start, newline - start);
            start = newline + 1U;
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.empty()) {
                continue;
            }
            auto parsed = parse_message(line);
            if (!parsed) {
                // A line the engine sent that this client cannot read is the
                // engine's problem to fix, not a reason to drop the
                // connection and lose everything else on it.
                continue;
            }
            if (auto* response = std::get_if<Response>(&*parsed)) {
                const std::lock_guard guard{mutex_};
                if (const auto found = pending_.find(response->id); found != pending_.end()) {
                    // Moved, not copied: it can be a whole library.
                    found->second->response = std::move(*response);
                    arrived_.notify_all();
                }
                // A response to an id nobody is waiting for is dropped: the
                // caller timed out or went away, and there is nothing to do
                // with the answer.
                continue;
            }
            if (const auto* event = std::get_if<Event>(&*parsed)) {
                // A job event is delivered to whoever is waiting on that job
                // as well as to the general handler: run_job must not depend
                // on a caller having installed one, and a caller that did
                // install one should still see everything.
                if (event->name == "job.progress" || event->name == "job.finished") {
                    const auto identity = event->data.find("job_id");
                    if (identity != event->data.end() && identity->is_string()) {
                        std::shared_ptr<RunningJob> waiting;
                        {
                            const std::lock_guard guard{mutex_};
                            if (const auto found = jobs_.find(identity->get<std::string>());
                                found != jobs_.end()) {
                                waiting = found->second;
                            }
                        }
                        if (waiting) {
                            if (event->name == "job.progress") {
                                if (waiting->on_progress) {
                                    waiting->on_progress(event->data);
                                }
                            } else {
                                const std::lock_guard guard{mutex_};
                                waiting->outcome = event->data.value("outcome", Json::object());
                                arrived_.notify_all();
                            }
                        } else if (event->name == "job.finished") {
                            // Finished before run_job knew its name -- or a
                            // job nobody here waits on: kept a while for it.
                            const std::lock_guard guard{mutex_};
                            finished_early_.emplace_back(
                                identity->get<std::string>(),
                                event->data.value("outcome", Json::object()));
                            while (finished_early_.size() > max_finished_early) {
                                finished_early_.pop_front();
                            }
                        }
                    }
                }
                EventHandler handler;
                {
                    const std::lock_guard guard{handler_mutex_};
                    handler = handler_;
                }
                if (handler) {
                    handler(*event);
                }
            }
        }
        pending.erase(0, start);
        searched = searched > start ? searched - start : 0;
    }
    // Still open means nobody here closed it: the other side went away.
    const bool dropped = open_.exchange(false) && !closed_.load();
    fail_everything("the engine closed the connection");
    if (dropped) {
        std::function<void()> handler;
        {
            const std::lock_guard guard{handler_mutex_};
            handler = closed_handler_;
        }
        if (handler) {
            handler();
        }
    }
}

bool Client::await_readable(std::chrono::steady_clock::time_point& heard,
                            std::optional<std::chrono::steady_clock::time_point>& asked) {
    while (open_.load()) {
        const auto now = std::chrono::steady_clock::now();
        const auto due = asked ? *asked + liveness_.patience : heard + liveness_.idle;
        if (now >= due) {
            if (asked) {
                return false;
            }
            send_ping();
            asked = now;
            continue;
        }
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(due - now);
        pollfd watched{.fd = descriptor_, .events = POLLIN, .revents = 0};
        const auto ready = ::poll(&watched, 1, static_cast<int>(left.count()));
        if (ready < 0 && errno != EINTR) {
            // Left to recv to report: it says why.
            return true;
        }
        if (ready > 0) {
            // Readable, hung up or failed: recv tells which.
            return true;
        }
    }
    return true;
}

void Client::send_ping() {
    // An id of its own, answered to nobody: the answer only has to arrive.
    // Not through write_line: that waits for a writer that may be stuck
    // sending to the very peer in question, and this thread is the one that
    // must notice it is gone. A ping that cannot go out now counts as asked;
    // a connection that cannot take a few bytes for the whole patience is no
    // better than a silent one.
    std::int64_t id = 0;
    {
        const std::lock_guard guard{mutex_};
        id = next_id_++;
    }
    std::unique_lock writing{write_mutex_, std::try_to_lock};
    if (!writing.owns_lock()) {
        return;
    }
    // Avoid a write if the socket is already backpressured. Even if poll
    // says it is writable, the send can still be short.
    pollfd room{.fd = descriptor_, .events = POLLOUT, .revents = 0};
    if (::poll(&room, 1, 0) <= 0 || (room.revents & POLLOUT) == 0) {
        return;
    }
    auto line =
        encode_message(Request{.id = id, .method = "session.ping", .params = Json::object()});
    line.push_back('\n');
    std::size_t written = 0;
    while (written < line.size()) {
        const auto sent = ::send(descriptor_, line.data() + written, line.size() - written,
                                 MSG_NOSIGNAL | MSG_DONTWAIT);
        if (sent < 0 && errno == EINTR) {
            continue;
        }
        if (sent <= 0) {
            // A partial ping would run into the next writer's request.
            if (written != 0) {
                ::shutdown(descriptor_, SHUT_RDWR);
            }
            return;
        }
        written += static_cast<std::size_t>(sent);
    }
}

core::Result<Json> Client::call(const std::string& method, const Json& params,
                                const std::chrono::milliseconds timeout) {
    auto slot = std::make_shared<Pending>();
    std::int64_t id = 0;
    {
        const std::lock_guard guard{mutex_};
        if (!failure_.empty()) {
            return std::unexpected(
                core::Error{.code = core::ErrorCode::io, .message = failure_, .context = {}});
        }
        id = next_id_++;
        pending_.emplace(id, slot);
    }

    const auto sent =
        write_line(encode_message(Request{.id = id, .method = method, .params = params}));
    if (!sent) {
        const std::lock_guard guard{mutex_};
        pending_.erase(id);
        return std::unexpected(sent.error());
    }

    std::unique_lock lock{mutex_};
    const auto answered = arrived_.wait_for(
        lock, timeout, [&slot] { return slot->response.has_value() || slot->abandoned; });
    pending_.erase(id);
    if (!answered) {
        // A timeout is an error, not a hang. An engine that has gone away
        // must not wedge the thread that asked it something.
        return std::unexpected(core::Error{.code = core::ErrorCode::io,
                                           .message = "the engine did not answer in time",
                                           .context = {{.key = "method", .value = method}}});
    }
    if (!slot->response) {
        return std::unexpected(
            core::Error{.code = core::ErrorCode::io,
                        .message = failure_.empty() ? "the connection was lost" : failure_,
                        .context = {{.key = "method", .value = method}}});
    }
    auto& response = *slot->response;
    if (response.error) {
        // The wire code is mapped back by name; an unknown one lands on
        // invariant rather than failing, so a newer engine reporting
        // something this client has never heard of is still usable.
        core::Error error{.code = error_code_from_name(response.error->code),
                          .message = response.error->message,
                          .context = {}};
        for (const auto& [key, value] : response.error->context.items()) {
            error.context.push_back(
                {.key = key, .value = value.is_string() ? value.get<std::string>() : value.dump()});
        }
        return std::unexpected(std::move(error));
    }
    return response.result ? std::move(*response.result) : Json{};
}

core::Result<Json> Client::run_job(const std::string& job, const Json& params,
                                   const std::function<void(const Json&)>& on_progress,
                                   const core::CancellationToken& cancellation) {
    Json submission = Json::object();
    submission["job"] = job;
    if (!params.is_null() && !params.empty()) {
        submission["params"] = params;
    }
    auto submitted = call("job.submit", submission);
    if (!submitted) {
        return std::unexpected(std::move(submitted.error()));
    }
    const auto identity = submitted->find("job_id");
    if (identity == submitted->end() || !identity->is_string()) {
        return std::unexpected(core::Error{.code = core::ErrorCode::backend,
                                           .message = "the engine did not name the job it started",
                                           .context = {{.key = "job", .value = job}}});
    }
    return await_job(identity->get<std::string>(), on_progress, cancellation);
}

core::Result<Json> Client::await_job(const std::string& job_id,
                                     const std::function<void(const Json&)>& on_progress,
                                     const core::CancellationToken& cancellation) {
    auto slot = std::make_shared<RunningJob>();
    slot->on_progress = on_progress;
    {
        const std::lock_guard guard{mutex_};
        // Done already, while job.submit's answer was on its way here.
        if (const auto early =
                std::ranges::find(finished_early_, job_id, &std::pair<std::string, Json>::first);
            early != finished_early_.end()) {
            slot->outcome = std::move(early->second);
            finished_early_.erase(early);
        }
        jobs_.emplace(job_id, slot);
    }

    // No overall timeout: a scan legitimately runs for minutes. What bounds
    // the wait is the connection dying, which abandons the job, or the caller
    // cancelling.
    bool asked_to_stop = false;
    std::unique_lock lock{mutex_};
    while (!slot->outcome && !slot->abandoned) {
        arrived_.wait_for(lock, std::chrono::milliseconds{100});
        if (!asked_to_stop && cancellation.is_cancellation_requested()) {
            asked_to_stop = true;
            lock.unlock();
            static_cast<void>(call("job.cancel", Json{{"job_id", job_id}}));
            lock.lock();
        }
    }
    const auto outcome = slot->outcome;
    jobs_.erase(job_id);
    if (!outcome) {
        return std::unexpected(
            core::Error{.code = core::ErrorCode::io,
                        .message = failure_.empty() ? "the connection was lost" : failure_,
                        .context = {{.key = "job_id", .value = job_id}}});
    }
    return *outcome;
}

core::Result<void> Client::notify(const std::string& method, const Json& params) {
    return write_line(encode_message(Notification{.method = method, .params = params}));
}

} // namespace trackknife::protocol
