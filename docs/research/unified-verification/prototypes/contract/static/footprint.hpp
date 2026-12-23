#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "llvm/IR/Function.h"

#include "events.hpp"

namespace ttc {

/** Persistent state of the Tensix coprocessor that a kernel thread can change without going through a hook. */
enum class StateSpace : std::uint8_t {
    /** Backend configuration. The address is relative to the active configuration bank. */
    kConfig,
    /** Per-thread configuration, which includes the address modes. */
    kThreadConfig,
    /** Configuration of the THCON unit written by REG2FLOP. */
    kThconFlop,
    /** Templates of the macro-operation expander. */
    kMacroOperation,
    /** Recorded instruction sequence. The address is the first slot. */
    kReplay,
    /** SFPU configuration and programmable constants. */
    kSfpuConfig,
    /** Read of a programmable SFPU constant. The address is the local register, 11 to 14. */
    kSfpuConstantRead,
    /** Execution of a recorded instruction sequence. The address is the first slot and the value the length. */
    kReplayRead,
    /** An instruction or a configuration address that could not be decoded. */
    kUnresolved
};

/** One write to persistent state, or read of a programmable constant or of the replay buffer, found in the inlined code
 * of a thread. */
struct StateWrite {
    const llvm::Instruction* site{nullptr};
    StateSpace space{StateSpace::kUnresolved};
    std::optional<std::uint32_t> address;
    std::uint32_t mask{0xffffffffU};
    std::optional<std::uint32_t> value;
    /** Hook of the innermost enclosing function that reports its effect, or nullptr when no enclosing function does. */
    const Hook* reported_by{nullptr};
};

/**
 * Finds the writes to persistent coprocessor state and the reads of programmable constants and
 * of the replay buffer in `function`. Replays that a macro-operation template contains are not included.
 *
 * It decodes `.ttinsn` constants, words stored to the instruction buffer and stores to configuration registers. General
 * purpose registers, counters and data registers are not persistent state in this sense and are left out.
 *
 * @param bank_words Size of one configuration bank in words.
 */
[[nodiscard]] std::vector<StateWrite> CollectAccesses(
    const llvm::Function& function, const std::vector<Hook>& hooks, std::uint32_t bank_words);

/** Difference between the declared contract of an inlined function and what its code does. */
struct ContractGap {
    /** Hook at the entry of the function. */
    const llvm::Instruction* site{nullptr};
    /** Shared registers that the function relies on or loads although its contract does not say so. */
    std::uint32_t undeclared_uses{0};
    std::uint32_t undeclared_loads{0};
    /** Shared registers that the function may read before it loads them. The solver does not check these reads. */
    std::uint32_t unordered{0};
};

/**
 * Replaces the shared registers that each declared contract names by those that the inlined function really touches.
 *
 * A declared contract covers every instantiation of a function template. The code of one call is more precise. A
 * function with an access that cannot be decoded keeps its declared contract.
 *
 * @return The functions whose contract is incomplete or not fully checked.
 */
[[nodiscard]] std::vector<ContractGap> RefineContracts(
    const llvm::Function& function, std::vector<Hook>& hooks, std::uint32_t bank_words);

}  // namespace ttc
