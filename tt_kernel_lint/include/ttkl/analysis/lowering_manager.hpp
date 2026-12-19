#pragma once

#include <array>
#include <optional>

#include "llvm/Support/Error.h"

#include "ttkl/analysis/kernel_api_lowering.hpp"
#include "ttkl/compilation_ctx.hpp"

namespace tt::lint {

/** Reuses immutable rule schemas across JIT contexts. Each analysis owns its program and event IDs. */
class LoweringManager {
    std::array<std::optional<ApiFactSchema>, 3> schemas_;

public:
    /** Lazily builds a role's schema. The reference stays valid until the manager is moved or destroyed. */
    [[nodiscard]] llvm::Expected<const ApiFactSchema&> SchemaFor(ThreadRole role) &;
};

}  // namespace tt::lint
