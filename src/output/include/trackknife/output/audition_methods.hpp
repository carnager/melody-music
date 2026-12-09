// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/audio/local_audition.hpp"
#include "trackknife/protocol/dispatch.hpp"

namespace trackknife::output {

// The agent's side. Serves `audition.*` on this machine's audio, playing
// the streams the engine names.
void register_audition_methods(protocol::Dispatcher& dispatcher,
                               audio::LocalAuditionService& audition);

} // namespace trackknife::output
