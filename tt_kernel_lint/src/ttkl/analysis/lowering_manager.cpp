#include "ttkl/analysis/lowering_manager.hpp"

#include <cstddef>
#include <utility>

#include "llvm/Support/Error.h"

#include "ttkl/analysis/kernel_api_lowering.hpp"
#include "ttkl/compilation_ctx.hpp"
#include "ttkl/kernel_api/common.hpp"
#include "error_util.hpp"

namespace tt::lint {

llvm::Expected<const ApiFactSchema&> LoweringManager::SchemaFor(const ThreadRole role) & {
    ThreadKind thread{};
    switch (role) {
        case ThreadRole::kUnpack: thread = ThreadKind::kUnpack; break;
        case ThreadRole::kMath: thread = ThreadKind::kMath; break;
        case ThreadRole::kPack: thread = ThreadKind::kPack; break;
        default: return MakeError("invalid compute thread role");
    }
    auto& schema{schemas_[static_cast<std::size_t>(role)]};
    if (!schema) {
        auto built{ApiFactSchema::Build(thread)};
        if (!built) {
            return built.takeError();
        }
        schema.emplace(std::move(*built));
    }
    return *schema;
}

}  // namespace tt::lint
