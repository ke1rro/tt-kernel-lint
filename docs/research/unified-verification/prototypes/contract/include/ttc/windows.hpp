#pragma once

#include <cstdint>

namespace ttc {

/** Tiles of the destination register section that the thread acquired. Must be given back before the kernel ends. */
struct DestSection {
    static constexpr std::uint32_t kId{0};
    static constexpr std::uint32_t kInstances{1};
    static constexpr bool kMustClose{true};
};

/** Tiles that the consumer of a circular buffer waited for. */
struct ReadableTiles {
    static constexpr std::uint32_t kId{1};
    static constexpr std::uint32_t kInstances{64};
    static constexpr bool kMustClose{false};
};

/** Tiles that the producer of a circular buffer reserved. */
struct WritableTiles {
    static constexpr std::uint32_t kId{2};
    static constexpr std::uint32_t kInstances{64};
    static constexpr bool kMustClose{false};
};

/**
 * Registers of the MATH thread that operations load once and rely on later.
 *
 * Cells 0 to 2 are the programmable SFPU constants LReg[12] to LReg[14]. Cells 3 to 6 are the slots 0-7, 8-15, 16-23
 * and 24-31 of the replay buffer. A cell is held by one owner, so two operations that share a cell conflict even if
 * they use different replay slots of it.
 */
inline constexpr std::uint32_t kSharedRegisters{7};
inline constexpr std::uint32_t kUpperReplay{0x60};
/** Owner of the cells that FPU operations load. The seat of the unit tells which operation it is. */
inline constexpr std::uint32_t kFpuOwner{0xfffe};

/** What a contract says about the hooks of the functions that its function calls. */
enum class CalleeHooks : std::uint8_t {
    /** They stand. */
    kApply,
    /** They are replaced: the function leaves the state of the execution units alone. */
    kPreserveUnits,
    /** They are replaced: the function may change the state of the execution units. */
    kForgetUnits
};

}  // namespace ttc
