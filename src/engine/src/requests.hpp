// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "trackknife/protocol/client.hpp"

#include <limits>

namespace trackknife::engine::requests {

// A failed connection and a failed request have the same result type. Keep
// the client's lifetime through the call, including when a link reconnects.
using Connection = core::Result<std::shared_ptr<protocol::Client>>;
using protocol::Json;

[[nodiscard]] inline core::Error malformed(std::string detail) {
    return core::Error{.code = core::ErrorCode::backend,
                       .message = "the engine sent an answer this client cannot read",
                       .context = {{.key = "detail", .value = std::move(detail)}}};
}

inline core::Result<Json> call(const Connection& client, const std::string& method,
                               const Json& params = Json::object(),
                               std::chrono::milliseconds timeout = std::chrono::seconds{10}) {
    if (!client) {
        return std::unexpected(client.error());
    }
    return (*client)->call(method, params, timeout);
}

inline core::Result<Json> run_job(const Connection& client, const std::string& job,
                                  const Json& params,
                                  const std::function<void(const Json&)>& progress,
                                  const core::CancellationToken& cancellation) {
    if (!client) {
        return std::unexpected(client.error());
    }
    return (*client)->run_job(job, params, progress, cancellation);
}

inline core::Result<void> acknowledge(core::Result<Json> answer) {
    return std::move(answer).transform([](Json&&) {});
}

// An ordered response cannot drop a row without assigning every later
// result to the wrong file. Other methods may return a subset or a count.
enum class Rows { ordered, subset, count };
struct Batch {
    const char* method;
    const char* input;
    const char* output;
    Rows rows{Rows::ordered};
    std::size_t limit{std::numeric_limits<std::size_t>::max()};
};

// Keep only one request and its reply in JSON. A catalogue query with no
// inputs still reaches the engine once, so it reports connection errors too.
template <typename Result, typename Input, typename Encode, typename Collect>
core::Result<Result> batches(const Connection& client, Batch request,
                             const std::vector<Input>& items,
                             const core::CancellationToken& cancellation, Encode encode,
                             Collect collect, Json params = Json::object()) {
    constexpr std::size_t budget = 256U * 1024U;
    Result result{};
    if constexpr (requires { result.reserve(items.size()); }) {
        if (request.rows == Rows::ordered) {
            result.reserve(items.size());
        }
    }
    std::size_t first = 0;
    do {
        if (cancellation.is_cancellation_requested()) {
            return core::fail(core::ErrorCode::cancelled, "reading cancelled");
        }
        auto& chunk = params[request.input];
        chunk = Json::array();
        std::size_t bytes = 0;
        while (first + chunk.size() < items.size() && chunk.size() < request.limit) {
            Json item = encode(items[first + chunk.size()]);
            const auto size = item.dump().size() + 1U;
            if (!chunk.empty() && bytes + size > budget) {
                break;
            }
            chunk.push_back(std::move(item));
            bytes += size;
        }
        auto answer = call(client, request.method, params);
        if (!answer) {
            return std::unexpected(std::move(answer.error()));
        }
        const auto invalid = [&request] {
            return core::fail(core::ErrorCode::backend, "the engine sent an invalid batch",
                              {{"method", request.method}, {"detail", request.output}});
        };
        const auto rows = answer->find(request.output);
        if (rows == answer->end() || !rows->is_array() ||
            (request.rows == Rows::ordered && rows->size() != chunk.size()) ||
            (request.rows == Rows::count && rows->size() != 1)) {
            return invalid();
        }
        for (const auto& row : *rows) {
            if (!collect(result, row)) {
                return invalid();
            }
        }
        first += chunk.size();
    } while (first < items.size());
    return result;
}

} // namespace trackknife::engine::requests
