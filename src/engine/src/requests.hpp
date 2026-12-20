// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "trackknife/protocol/client.hpp"

namespace trackknife::engine::requests {

// A failed connection and a failed request have the same result type. Keep
// the client's lifetime through the call, including when a link reconnects.
using Connection = core::Result<std::shared_ptr<protocol::Client>>;
using protocol::Json;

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

} // namespace trackknife::engine::requests
