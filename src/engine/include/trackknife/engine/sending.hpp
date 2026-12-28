// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/engine/job_methods.hpp"
#include "trackknife/protocol/dispatch.hpp"

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace trackknife::engine {

// This engine's files sent into another engine's library -- the sending half
// of Receptions, there.
//
//   files.send {address, password, files: [{path, target}]}  (a job)
//     -> {sent: [{path, target, revision}], failed: [{path, reason}]}
//
// Each file is announced there, its bytes sent over that engine's stream
// port while they are read here, and taken once that engine has the bytes
// read here; what is sent stays here. Progress is in bytes.
void register_send_jobs(JobCatalog& jobs);

// The outbox: where the tagger moves files on their way to another engine's
// library, journaled and undone as any move is, until they are sent and the
// tagger lets them go.
//
//   files.outbox {folders?: [name]} -> {path}   (the folders made in it)
//   files.release_sent {paths} -> {}   (removes them, inside the outbox only)
//
// `released` is told which files went: what names them here names nothing.
void register_outbox_methods(protocol::Dispatcher& dispatcher, std::filesystem::path outbox,
                             std::function<void(const std::vector<std::string>&)> released);

} // namespace trackknife::engine
