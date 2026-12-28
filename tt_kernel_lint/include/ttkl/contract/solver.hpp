#pragma once

#include <array>
#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "llvm/IR/Function.h"

#include "ttkl/contract/hardware_effect.hpp"
#include "ttkl/contract/hook.hpp"
#include "ttkl/contract/property_state.hpp"
#include "ttkl/contract/register_map.hpp"

namespace tt::lint::contract {

struct SolverOptions {
    /** Abstract states kept apart per block before they are joined into one. */
    std::size_t partition_limit{64};
    /** False joins every state that reaches a block, which is the classic path-insensitive analysis. */
    bool path_sensitive{true};
    Architecture architecture{Architecture::kWormhole};
};

/** One way in which a requirement of a hook fails. */
struct Failure {
    Requirement requirement;
    /** Number of reaching states in which it fails like this. */
    std::uint32_t states{0};
    /** Branch outcomes assumed by the state with the fewest of them. */
    std::vector<std::string> path;
};

/** Outcome of one hook over all abstract states that reach it. */
struct SiteReport {
    const Hook* hook{nullptr};
    std::uint32_t satisfied{0};
    std::uint32_t violated{0};
    std::uint32_t undecided{0};
    /** States in which a silent zone hides that a requirement does not hold. */
    std::uint32_t silenced{0};
    /** A violated requirement of the state with the fewest branch facts, or an undecided one if nothing is violated. */
    Requirement witness{};
    /** Every requirement that some reaching state violates. The witness is one of them. */
    std::set<std::pair<Clause, Slot>> failed;
    /** Every requirement that fails, once for each pair of values, in the order in which they were found. */
    std::vector<Failure> failures;
    /** Every requirement that is undecided in some reaching state. */
    std::set<std::pair<Clause, Slot>> unknown;
    /** For windows: whether every undecided state knows which numbers it compares, although not their order. */
    bool compares_known_numbers{true};
    /** For windows: run-time values that some undecided state compares. */
    std::set<const llvm::Value*> compared_values;
    /** Branch outcomes assumed by the state that produced the witness. */
    std::vector<std::string> path;
};

/** Part of the thread that the verdicts do not account for. */
struct CoverageGap {
    enum class Kind : std::uint8_t {
        /** A call that could not be inlined. Everything is unknown after it. */
        kOpaqueCall,
        /** A function of the library that reports to have no contract. What was unset before is unknown after it. */
        kNoContract,
        /** A function that addresses a buffer without a contract on its tiles. */
        kUnstatedBufferUse,
        /** A write to state that no contract describes, while an operation is configured. */
        kUncoveredWrite,
        /** An instruction or an address that could not be decoded. */
        kUndecodedWrite,
        /** A read of a shared register outside every operation scope. */
        kUnscopedRegisterRead,
        /** Inline assembly with an unknown effect. */
        kUnknownAssembly,
        /** A volatile store whose address could not be traced. It may reach a configuration register. */
        kUntracedStore,
        /** Silent zones that are not balanced, or nested too deeply. */
        kUnbalancedSilentZone,
        /** No path reaches the end of the kernel, where open operations and sections are checked. */
        kEndlessKernel,
    };
    Kind kind{};
    const llvm::Instruction* site{nullptr};
    friend auto operator<=>(const CoverageGap&, const CoverageGap&) = default;
};

struct SolverResult {
    std::vector<Hook> hooks;
    /** One report for each hook that some state reaches, in program order. */
    std::vector<SiteReport> sites;
    std::vector<CoverageGap> gaps;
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
 *
 * @param registers Registers behind the operand fields, for writes that no contract reports.
 * @param names Receives the names that the result refers to.
 */
[[nodiscard]] SolverResult Solve(
    llvm::Function& function, const RegisterMap& registers, Names& names, const SolverOptions& options);

}  // namespace tt::lint::contract
