#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "llvm/ADT/SmallVector.h"

namespace tt::lint::contract {

/** Tensix generation whose instruction encoding and configuration layout apply. */
enum class Architecture : std::uint8_t { kWormhole, kBlackhole };

/** Persistent coprocessor state that outlives the LLK call that touches it. */
enum class StateSpace : std::uint8_t {
    /** Backend configuration. The address is a word index inside one configuration bank. */
    kConfig,
    /** Configuration private to one TRISC thread, address modes included. The address is a word index. */
    kThreadConfig,
    /**
     * Macro-operation expander. Addresses 0 to 8 are the template words, 9 is the mask that MOP_CFG sets. A read runs
     * the template that its value names: 0 for the masked loop and 1 for the double loop.
     */
    kMacroOperation,
    /** Recorded instruction sequence. The address is the first slot and the value the number of slots. */
    kReplay,
    /**
     * SFPU configuration and programmable constants. The address is the SFPCONFIG destination: 0 to 3 instruction
     * templates, 4 to 7 sequences, 8 macro options, 11 to 14 constants, 15 lane configuration.
     */
    kSfpuConfig,
    /**
     * Address mode of the MATH thread that moves the Dst counter. The address is its index, 0 to 7. A write is reported
     * in addition to the one to kThreadConfig. Reads are reported only for the loads and stores of the SFPU. On
     * Wormhole they are taken to run while ADDR_MOD_SET_Base is set, which selects the modes 4 to 7.
     */
    kAddressMode,
    /** SFPU data registers LReg[0] to LReg[7]. A write may reach only the lanes that are enabled when it executes. */
    kSfpuData,
    /** An access that may touch any of the other spaces. */
    kUnresolved,
};

enum class AccessKind : std::uint8_t {
    kRead,
    kWrite,
    /** Reads a sequence of SFPLOADMACRO and runs the instruction templates that it selects. */
    kRun,
};

/** One access to persistent state. */
struct HardwareEffect {
    StateSpace space{StateSpace::kUnresolved};
    AccessKind access{AccessKind::kWrite};
    /** Absent when the instruction does not determine it. The access may then cover any part of `space`. */
    std::optional<std::uint32_t> address;
    /** Bits of the word that a write can change. Meaningless for a read. */
    std::uint32_t mask{0xffffffffU};
    /**
     * New content of the bits in `mask`, zero elsewhere. Absent when the instruction does not determine it. A write to
     * kSfpuConfig reaches only the lanes that are enabled when it executes.
     */
    std::optional<std::uint32_t> value;
    /** Whether the access happens at `address` for every value of the unknown bits of the instruction. */
    bool is_certain{false};
};

/** An instruction word of which only the bits in `known` have been determined. */
struct InstructionWord {
    std::uint32_t known{0};
    std::uint32_t bits{0};

    /** Returns the field `mask` at `shift`, or nullopt unless all of its bits are known. */
    [[nodiscard]] constexpr std::optional<std::uint32_t> Field(const unsigned shift, const std::uint32_t mask) const {
        return ((known >> shift) & mask) == mask ? std::optional{(bits >> shift) & mask} : std::nullopt;
    }
};

/**
 * Appends every access to persistent state that the Tensix instruction `word` can make by itself.
 *
 * Reads are reported for kMacroOperation, kReplay, kSfpuConfig, kAddressMode and kSfpuData, which are the spaces whose
 * content one operation can leave behind for another. The lane configuration is an exception: every SFPU instruction
 * depends on it, and only an explicit move from it is reported. Reads of kConfig and kThreadConfig are not reported.
 * Instructions that a macro-operation, a replay or SFPLOADMACRO later issues are not expanded. SFPLOADMACRO is reported
 * as a read of its sequence only. RegistersUsedBySequence() tells what else it depends on.
 *
 * A write that selects the other configuration bank or resets a bank is reported as a kConfig write without address. An
 * SFPU instruction whose destination is 12 or higher is reported both as a template write and as an executed
 * instruction, because the lane configuration decides between the two. Its reads of kSfpuData are left out, because
 * it has no result there.
 *
 * SFPTRANSP and the loads that keep one half of a register are not reported as reads of kSfpuData. The extra writes
 * that a lane configuration can enable for SFPLOAD and SFPSWAP are not reported.
 *
 * @return False when the opcode is unknown or unassigned on `architecture`. A kUnresolved write is appended then.
 */
[[nodiscard]] bool AppendInstructionEffects(
    InstructionWord word, Architecture architecture, llvm::SmallVectorImpl<HardwareEffect>& effects);

/**
 * Returns the SFPU configuration registers that SFPLOADMACRO uses when it runs `sequence`, one bit for each address.
 *
 * They are the instruction templates that the sequence issues, and the macro options if it stores or delays anything.
 */
[[nodiscard]] constexpr std::uint32_t RegistersUsedBySequence(const std::uint32_t sequence) noexcept {
    constexpr std::uint32_t kSubunits{4};
    constexpr std::uint32_t kStoreSubunit{3};
    constexpr std::uint32_t kFirstTemplateSelector{4};
    constexpr std::uint32_t kMacroOptions{1U << 8};
    std::uint32_t registers{0};
    for (std::uint32_t subunit{0}; subunit < kSubunits; ++subunit) {
        const std::uint32_t step{sequence >> (8 * subunit)};
        const std::uint32_t selector{step & 7U};
        const std::uint32_t delay{(step >> 3) & 7U};
        if (selector >= kFirstTemplateSelector) {
            registers |= 1U << (selector - kFirstTemplateSelector);
        }
        if (selector != 0 && (delay != 0 || subunit == kStoreSubunit)) {
            registers |= kMacroOptions;
        }
    }
    return registers;
}

/**
 * Whether `word` drives the SFPU, synchronizes, moves counters or writes configuration.
 *
 * False for instructions that use the FPU, the unpackers or the packers, for macro-operations, and if the opcode is not
 * known.
 */
[[nodiscard]] bool BelongsToSfpuCode(InstructionWord word, Architecture architecture);

/** Whether `word` is an SFPU load or store of the destination register, with the address in its lowest bits. */
[[nodiscard]] bool AccessesDestFromSfpu(InstructionWord word);

/** Returns the TT-Metal mnemonic of `opcode`, or an empty view when it is unassigned on `architecture`. */
[[nodiscard]] std::string_view InstructionMnemonic(std::uint8_t opcode, Architecture architecture);

}  // namespace tt::lint::contract
