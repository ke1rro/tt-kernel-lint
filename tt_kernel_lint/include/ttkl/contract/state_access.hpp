#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "llvm/IR/Function.h"
#include "llvm/IR/Instructions.h"

#include "ttkl/contract/hardware_effect.hpp"

namespace tt::lint::contract {

/** One access to persistent coprocessor state found in the inlined code of a thread. */
struct StateAccess {
    const llvm::Instruction* site{nullptr};
    HardwareEffect effect;
    /** Whether the access happens at `effect.address` whenever the instruction runs. */
    bool is_certain{false};
    /**
     * Replay slot of the instruction, when it is recorded here and runs when the slot is replayed. An instruction that
     * is recorded and runs at once has two accesses.
     */
    std::optional<std::uint32_t> recorded_slot;
    /** The stored word, when the access writes a template of the macro-operation expander. */
    std::optional<InstructionWord> template_word;
};

/** An SFPU load or store of the destination register whose address lies beyond the first tile. */
struct FarDestAccess {
    llvm::Instruction* site{nullptr};
    /** Number of whole tiles in the address. */
    std::uint32_t tiles{0};
};

/** Everything that the inlined code of a thread does to persistent state, as far as it could be decoded. */
struct ThreadAccesses {
    std::vector<StateAccess> accesses;
    /** Inline assembly whose effect is not known. */
    std::vector<const llvm::CallBase*> unknown_assembly;
    /** Volatile stores whose address could not be traced to a memory region. */
    std::vector<const llvm::Instruction*> untraced_stores;
    /** Instructions that BelongsToSfpuCode() rejects. */
    std::vector<const llvm::Instruction*> beyond_sfpu;
    /** Without the ones that are only recorded, and the ones whose address is not known. */
    std::vector<FarDestAccess> far_dest_accesses;
};

/**
 * Finds the accesses to persistent coprocessor state in `function`.
 *
 * Decodes `.ttinsn` words, words stored to the instruction buffer, SFPI builtins and stores to memory-mapped
 * configuration. A word or an address that is only partly known produces an access that covers every possibility.
 * Running a macro-operation is a read of kMacroOperation. What its templates do is not expanded.
 */
[[nodiscard]] ThreadAccesses CollectAccesses(llvm::Function& function, Architecture architecture);

/** Number of 32-bit words in one configuration bank. */
[[nodiscard]] constexpr std::uint32_t ConfigurationBankWords(const Architecture architecture) noexcept {
    constexpr std::uint32_t kWormholeWords{47 * 4};
    constexpr std::uint32_t kBlackholeWords{56 * 4};
    return architecture == Architecture::kBlackhole ? kBlackholeWords : kWormholeWords;
}

}  // namespace tt::lint::contract
