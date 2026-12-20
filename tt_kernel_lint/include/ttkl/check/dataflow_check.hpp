#pragma once

#include <mutex>
#include <span>
#include <vector>

#include "llvm/Support/Error.h"

#include "ttkl/analysis/kernel_api_lowering.hpp"
#include "ttkl/analysis/lowering_manager.hpp"
#include "ttkl/check/check.hpp"
#include "ttkl/check/checker.hpp"

namespace tt::lint {

/**
 * Translates solver findings from one AnalyzeKernel() run into user-facing Diagnostics.
 *
 * Classifies each finding into `tt-exu-state`, `tt-dst-lifecycle`, `tt-dest-acc`, or `tt-kernel-exit`, emitting one
 * diagnostic per reported site together with origin, initial-state, cleanup, and SDK-site notes.
 */
[[nodiscard]] std::vector<Diagnostic> FindingsToDiagnostics(
    const KernelAnalysis& analysis, const ApiFactSchema& schema);

/**
 * LintCheck provider wrapping LoweringManager and AnalyzeKernel() for all compute EXU, singleton resource, and
 * kernel-exit invariants in rules_db.hpp. Safe for concurrent Run() calls across worker threads.
 */
class DataflowCheck final : public LintCheck {
    mutable std::mutex lowering_mutex_;
    mutable LoweringManager lowering_;

public:
    DataflowCheck() = default;

    [[nodiscard]] std::span<const CheckInfo> Checks() const noexcept override;

    [[nodiscard]] llvm::Error Run(
        clang::ASTContext& ast, const CheckContext& context, std::vector<Diagnostic>& diagnostics) const override;
};

}  // namespace tt::lint
