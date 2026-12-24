#pragma once

#include <cstddef>
#include <map>
#include <string>

#include "llvm/Support/Error.h"

#include "ttkl/compilation_ctx.hpp"
#include "ttkl/contract/contract_library.hpp"
#include "ttkl/contract/hook_attachment.hpp"
#include "ttkl/contract/kernel_lowering.hpp"
#include "ttkl/contract/report.hpp"

namespace tt::lint::contract {

struct CheckOptions {
    /** Abstract states kept apart per block before they are joined. */
    std::size_t partition_limit{64};
    /** False joins all states at every block. Faster, but fewer requirements are decided. */
    bool path_sensitive{true};
};

/** Checks JIT compilation contexts against a contract library. Not safe for concurrent use. */
class ContractChecker {
    ContractLibrary library_;
    CheckOptions options_;
    std::map<std::string, HookAttachment> attachments_;

    [[nodiscard]] llvm::Expected<const HookAttachment*> AttachmentFor(const CompileCommand& command);

public:
    explicit ContractChecker(ContractLibrary library, CheckOptions options = {});

    /**
     * Analyzes one thread.
     *
     * @return An error when the context is not supported or cannot be compiled. Such a context has no verdict.
     */
    [[nodiscard]] llvm::Expected<ThreadReport> Check(const Context& context);

    /** Returns the IR that Check analyzes. */
    [[nodiscard]] llvm::Expected<LoweredThread> Lower(const Context& context);
};

}  // namespace tt::lint::contract
