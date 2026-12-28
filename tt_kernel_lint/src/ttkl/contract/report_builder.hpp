#pragma once

#include <span>
#include <string>

#include "ttkl/contract/contract_library.hpp"
#include "ttkl/contract/report.hpp"
#include "ttkl/contract/solver.hpp"

namespace tt::lint::contract {

/**
 * Describes a solver result without references to the IR.
 *
 * @param function The analyzed function, unchanged since the result was computed.
 * @param operations Names of the operations that own shared registers, as in HookAttachment::operations().
 */
void DescribeResult(
    llvm::Function& function,
    const SolverResult& result,
    const Names& names,
    std::span<const std::string> operations,
    std::span<const UncertainConsequence> consequences,
    ThreadReport& report);

}  // namespace tt::lint::contract
