#pragma once

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/Error.h"

#include "ttkl/capture.hpp"

namespace tt::lint::contract {

/** One kernel thread as fully inlined LLVM IR in which every hook is a call to `ttc::lowered::Event`. */
struct LoweredThread {
    std::unique_ptr<llvm::LLVMContext> context;
    std::unique_ptr<llvm::Module> module;
    double parse_seconds{0};
    double optimize_seconds{0};
};

/**
 * Compiles a captured JIT context to IR.
 *
 * @param include_directories Searched before the directories of the command, so that they can replace
 * `sanitizer/api.h`.
 * @param replacements Files whose contents replace installed headers, as pairs of original path and replacement path.
 * @return An error when the command cannot be translated or Clang rejects the translation unit.
 */
[[nodiscard]] llvm::Expected<LoweredThread> LowerThread(
    const tt::lint::Context& context,
    const std::vector<std::string>& include_directories,
    const std::vector<std::pair<std::string, std::string>>& replacements);

}  // namespace tt::lint::contract
