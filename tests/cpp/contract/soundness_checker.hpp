#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "llvm/ADT/StringRef.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instruction.h"
#include "llvm/Support/Error.h"

#include "soundness_solver_adapter.hpp"

namespace tt::lint::soundness {

/** Way in which a verdict of the solver contradicts a concrete run. */
enum class DefectKind : std::uint8_t {
    /** A run reaches a hook for which the solver has no verdict. */
    kReachedButDead,
    /** A run violates an obligation that the solver neither reports nor leaves open. */
    kMissedViolation,
    /** A run violates an obligation at a hook that the solver considers silent in every state. */
    kWronglySilenced,
    /** The solver says that the hook is violated on all states, but a run satisfies it. */
    kFalseViolation,
    /** The solver claims a violation in the last iteration, but a loop ends without one. */
    kFalseLastIteration
};

[[nodiscard]] llvm::StringRef Describe(DefectKind kind);

/** A wrong verdict together with the choices of a run that shows it. */
struct Defect {
    DefectKind kind{DefectKind::kMissedViolation};
    const llvm::Instruction* site{nullptr};
    std::string obligation;
    std::vector<std::uint64_t> choices;
};

/** Effort for the concrete runs of one function. */
struct ProbeSettings {
    /** Runs that enumerate all choices. If they do not suffice, as many random runs as in `random_runs` follow. */
    std::size_t exhaustive_runs{1024};
    std::size_t random_runs{1024};
    std::size_t step_limit{4096};
    std::uint64_t seed{0};
    /** Whether the runs check who loaded LReg[0] to LReg[7]. */
    bool tracks_data_registers{TracksDataRegisters()};
};

/** What a comparison covered. */
struct Coverage {
    std::size_t runs{0};
    std::size_t discarded_runs{0};
    std::size_t visits{0};
    std::size_t violations{0};
    std::size_t satisfied_sites{0};
    std::size_t definite_sites{0};
    std::size_t open_sites{0};
    std::size_t silenced_sites{0};
    std::size_t last_iteration_claims{0};
    std::size_t exhaustive_functions{0};

    Coverage& operator+=(const Coverage& other);
};

/**
 * Compares the verdicts of the solver on `function` with concrete runs.
 *
 * Every verdict that a run contradicts gives one defect for each hook and kind. Fails if the reference interpreter
 * does not support the function.
 */
[[nodiscard]] llvm::Expected<std::vector<Defect>> FindDefects(
    llvm::Function& function, const SolverSettings& solver, const ProbeSettings& probe, Coverage* coverage = nullptr);

}  // namespace tt::lint::soundness
