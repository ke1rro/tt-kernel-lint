#pragma once

#include <cstddef>
#include <set>
#include <string>
#include <vector>

#include "llvm/IR/Function.h"
#include "llvm/IR/Instruction.h"
#include "llvm/IR/Value.h"

namespace tt::lint::soundness {

/** Options of the solver that change its verdicts. */
struct SolverSettings {
    std::size_t partition_limit{64};
    bool is_path_sensitive{true};
};

/** What the solver says about one hook, or about a return instruction as the end of the thread. */
struct SiteVerdict {
    const llvm::Instruction* site{nullptr};
    /** Number of abstract states with each outcome. */
    unsigned satisfied{0};
    unsigned violated{0};
    unsigned undecided{0};
    unsigned silenced{0};
    /** Names of the obligations that some state violates or leaves open, spelled as by the reference semantics. */
    std::set<std::string> violated_obligations;
    std::set<std::string> open_obligations;
    /** The number that violates a window in the last iteration of its loop, or nullptr if there is no such claim. */
    const llvm::Value* violating_counter{nullptr};
};

/** Returns whether the solver checks who loaded the data registers LReg[0] to LReg[7]. */
[[nodiscard]] bool TracksDataRegisters();

/** Runs the solver on `function`. A hook that no abstract state reaches has no verdict in the result. */
[[nodiscard]] std::vector<SiteVerdict> RunSolver(llvm::Function& function, const SolverSettings& settings);

}  // namespace tt::lint::soundness
