#pragma once

#include "ttkl/compilation_ctx.hpp"
#include "ttkl/target_profile.hpp"

namespace ttc {

/** Returns the pinned profile for the architecture that `command` compiles for: Blackhole or, by default, Wormhole. */
[[nodiscard]] const tt::lint::ToolchainProfile& ProfileFor(const tt::lint::CompileCommand& command);

}  // namespace ttc
