#pragma once

#include <cstdint>
#include <optional>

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
    /** Templates of the macro-operation expander. The address is a word index. */
    kMacroOperation,
    /** Recorded instruction sequence. The address is the first slot and the value the number of slots. */
    kReplay,
    /** SFPU configuration and programmable constants. The address is the SFPCONFIG destination. */
    kSfpuConfig,
    /** An access that may touch any of the other spaces. */
    kUnresolved,
};

enum class AccessKind : std::uint8_t { kRead, kWrite };

/** One access to persistent state. */
struct HardwareEffect {
    StateSpace space{StateSpace::kUnresolved};
    AccessKind access{AccessKind::kWrite};
    /** Absent when the instruction does not determine it. The access may then be anywhere in `space`. */
    std::optional<std::uint32_t> address;
    /** Bits of the word that the access can change. */
    std::uint32_t mask{0xffffffffU};
    /** Absent when the instruction does not determine it. */
    std::optional<std::uint32_t> value;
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
 * Reads are reported for the replay buffer and for the programmable SFPU constants, which are the spaces whose content
 * one operation can leave behind for another. Instructions that a macro-operation or a replay later issues are not
 * expanded.
 *
 * @return False when the opcode is unknown or unassigned on `architecture`. A kUnresolved write is appended then.
 */
[[nodiscard]] bool AppendInstructionEffects(
    InstructionWord word, Architecture architecture, llvm::SmallVectorImpl<HardwareEffect>& effects);

}  // namespace tt::lint::contract
