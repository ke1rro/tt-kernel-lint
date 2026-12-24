#pragma once

#include <memory>
#include <span>

#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/Error.h"

#include "ttkl/compilation_ctx.hpp"
#include "ttkl/sfpi_toolchain.hpp"

namespace tt::lint::contract {

/** One kernel thread as inlined LLVM IR in which every hook is a call to a function of `ttkl::marker`. */
struct LoweredThread {
    std::unique_ptr<llvm::LLVMContext> context;
    std::unique_ptr<llvm::Module> module;
    double parse_seconds{0};
    double optimize_seconds{0};

    /** The function that runs the thread. LowerThread guarantees that it is defined. */
    [[nodiscard]] llvm::Function& Entry() const { return *module->getFunction("_start"); }
};

/**
 * Compiles a captured JIT context to IR.
 *
 * Code that follows an assertion of the library is analyzed under the assumption that the assertion holds, which the IR
 * states with `llvm.assume`. The assertion itself keeps a verdict of its own.
 *
 * @param headers Headers with contracts attached, which replace the installed ones.
 * @return An error when the command cannot be translated, Clang rejects the translation unit or it has no entry point.
 */
[[nodiscard]] llvm::Expected<LoweredThread> LowerThread(const Context& context, std::span<const FileOverlay> headers);

}  // namespace tt::lint::contract
