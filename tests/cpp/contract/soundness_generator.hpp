#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "llvm/IR/Function.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"

#include "soundness_solver_adapter.hpp"

namespace tt::lint::soundness {

/** A random function with hooks, and the solver options to analyze it with. */
struct GeneratedCase {
    std::unique_ptr<llvm::LLVMContext> context;
    std::unique_ptr<llvm::Module> module;
    llvm::Function* function{nullptr};
    SolverSettings solver;
    /** Passes that changed the function after it was generated, or an empty text. */
    std::string passes;
};

/**
 * Returns the function of `seed`. The same seed always gives the same function for the same `with_data_registers`,
 * which adds instructions that load and read LReg[0] to LReg[7].
 *
 * Each seed enables a random subset of the program features. The functions do not always terminate and may have
 * undefined behaviour for some inputs, which the checker takes into account.
 */
[[nodiscard]] GeneratedCase Generate(std::uint64_t seed, bool with_data_registers = TracksDataRegisters());

}  // namespace tt::lint::soundness
