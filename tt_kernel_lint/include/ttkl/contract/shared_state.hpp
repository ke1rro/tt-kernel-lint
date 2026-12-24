#pragma once

#include <cstdint>

namespace tt::lint::contract {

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

/**
 * Returns the owner of what one instance of an operation loads.
 *
 * `operation` is a number below 65536. The template arguments that the init and the execute function share follow it.
 * Instances with other arguments get another owner, up to collisions of a 16-bit hash.
 */
template <class... Arguments>
constexpr std::uint32_t Instance(const std::uint32_t operation, const Arguments... arguments) {
    constexpr std::uint32_t kPrime{0x01000193};
    std::uint32_t hash{0x811c9dc5};
    ((hash = (hash ^ static_cast<std::uint32_t>(arguments)) * kPrime), ...);
    return sizeof...(arguments) == 0 ? operation : ((hash ^ (hash >> 16)) << 16) | operation;
}

/**
 * What a contract says about reports of functions without a contract that its function calls.
 *
 * It replaces the effect of `unsupported()` and of nested register contracts. An `init` or `execute` of a callee still
 * applies.
 */
enum class CalleeHooks : std::uint8_t {
    /** They stand. */
    kApply,
    /** The function leaves the state of the execution units alone. */
    kPreserveUnits,
    /** The function may change the state of the execution units. */
    kForgetUnits
};

}  // namespace tt::lint::contract
