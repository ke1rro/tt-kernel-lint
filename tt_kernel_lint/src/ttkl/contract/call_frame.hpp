#pragma once

#include <array>
#include <optional>
#include <utility>

#include "llvm/ADT/DenseMapInfo.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/Instruction.h"

namespace tt::lint::contract {

/** One inlined call: the function and the place where it was inlined. */
using CallFrame = std::pair<const llvm::DISubprogram*, const llvm::DILocation*>;

[[nodiscard]] inline CallFrame FrameOf(const llvm::DILocation& location) {
    return {location.getScope()->getSubprogram(), location.getInlinedAt()};
}

/** Whether `path` belongs to TT-Metal or SFPI rather than to a kernel. */
[[nodiscard]] inline bool IsLibraryFile(const llvm::StringRef path) {
    constexpr std::array<llvm::StringLiteral, 6> kLibraryDirectories{
        "/tt_metal/hw/", "/tt_metal/tt-llk/", "/tt_metal/api/", "/tt_metal/third_party/", "/sfpi/", "/built/"};
    return llvm::any_of(kLibraryDirectories, [&](const llvm::StringRef directory) { return path.contains(directory); });
}

/** Calls `visit` with every inlined call around `site`, innermost first, until it returns false. */
template <class F>
void ForEachFrame(const llvm::Instruction& site, const F& visit) {
    for (const llvm::DILocation* place{site.getDebugLoc()}; place != nullptr; place = place->getInlinedAt()) {
        if (!visit(FrameOf(*place))) {
            return;
        }
    }
}

/**
 * Returns the call of the function that contains the hook marked by `site`.
 *
 * Nullopt when an optimization merged the hook with another one, so that its origin is lost.
 */
[[nodiscard]] inline std::optional<CallFrame> ReportingFrame(const llvm::Instruction& site) {
    constexpr llvm::StringLiteral kHookHeader{"sanitizer/api.h"};
    const llvm::DILocation* const marker{site.getDebugLoc()};
    const llvm::DILocation* const owner{marker != nullptr ? marker->getInlinedAt() : nullptr};
    if (owner == nullptr || owner->getLine() == 0 || !marker->getFilename().ends_with(kHookHeader)) {
        return std::nullopt;
    }
    return FrameOf(*owner);
}

}  // namespace tt::lint::contract
