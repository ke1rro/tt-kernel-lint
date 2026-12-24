#pragma once

#include <span>
#include <string>

#include "ttkl/contract/report.hpp"
#include "ttkl/contract/solver.hpp"

namespace tt::lint::contract {

/**
 * Describes a solver result without references to the IR.
 *
 * @param operations Names of the operations that own shared registers, as in HookAttachment::operations().
 */
void DescribeResult(
    const SolverResult& result, const Names& names, std::span<const std::string> operations, ThreadReport& report);

}  // namespace tt::lint::contract
