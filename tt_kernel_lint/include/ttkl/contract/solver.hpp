#pragma once

#include <array>
#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "llvm/IR/Function.h"

#include "ttkl/contract/property_state.hpp"
#include "ttkl/contract/hook.hpp"
#include "ttkl/contract/state_access.hpp"

namespace tt::lint::contract {

struct SolverOptions {
    /** Abstract states kept apart per block before they are joined into one. */
    std::size_t partition_limit{64};
    /** False joins every state that reaches a block, which is the classic path-insensitive analysis. */
    bool path_sensitive{true};
    /** Treat every write to persistent state that no hook reports as an unknown effect on the units of the thread. */
    bool distrust_unreported{false};
    /** Size of one configuration bank in words, used to decode those writes. */
    std::uint32_t bank_words{188};
};

/** Outcome of one hook over all abstract states that reach it. */
struct SiteReport {
    const Hook* hook{nullptr};
    std::uint32_t satisfied{0};
    std::uint32_t violated{0};
    std::uint32_t undecided{0};
    std::uint32_t silenced{0};
    /** A violated requirement of the state with the fewest branch facts, or an undecided one if nothing is violated. */
    Requirement witness{};
    /** Every requirement that some reaching state violates. The witness is one of them. */
    std::set<std::pair<Clause, Slot>> failed;
    /** Every requirement that is undecided in some reaching state. */
    std::set<std::pair<Clause, Slot>> unknown;
    /** For assertions: the condition depends on a register or on memory that other cores write. */
    bool reads_device{false};
    /** Branch outcomes assumed by the state that produced the witness. */
    std::vector<std::string> path;
};

struct SolverResult {
    std::vector<Hook> hooks;
    std::vector<SiteReport> sites;
    /** Calls that may run hooks but could not be inlined. They are treated as unknown effects. */
    std::vector<std::string> opaque_calls;
    /** Contracts that understate the function they are attached to. The analysis uses the real accesses. */
    std::vector<ContractGap> contract_gaps;
    std::size_t blocks{0};
    std::size_t transfers{0};
    std::size_t max_partitions{0};
    std::size_t joined_blocks{0};
};

/**
 * Computes the abstract states at every hook of `function` and evaluates the shared rules on them.
 *
 * A site is satisfied, violated or undecided per state. A state may be unreachable in a real run, so a violation is
 * definite only relative to the control flow and the branch facts that the analysis tracks.
 */
[[nodiscard]] SolverResult Solve(llvm::Function& function, Names& names, const SolverOptions& options);

}  // namespace tt::lint::contract
