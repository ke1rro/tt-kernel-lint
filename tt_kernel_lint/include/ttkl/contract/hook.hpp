#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "llvm/IR/InstrTypes.h"

namespace tt::lint::contract {

enum class HookKind : std::uint8_t {
    kConfigure,
    kReconfigure,
    kInit,
    kExecute,
    kUninit,
    kUnsupported,
    kThreadInit,
    kSilentPush,
    kSilentPop,
    kWindowOpen,
    kWindowUse,
    kWindowClose,
    kWindowDrop,
    kAssertion,
    kExit,
    /** A call that may run any hook. It leaves nothing known, windows included. */
    kOpaque,
    kWindowCover,
    kRegistersUse,
    kRegistersLoad,
    kRegistersForget,
    kContractPush,
    kContractPop
};

/** Groups of slots. Windows belong to the thread, the other groups to one execution unit. */
enum class Bank : std::uint8_t { kControl, kOperand, kSnapshot, kRecord, kWindow, kRegister };

/** Slots of a window have this unit. Their field is the window id times kWindowInstances plus the instance. */
inline constexpr std::uint8_t kWindowUnit{4};
inline constexpr std::uint8_t kExecutionUnits{4};
inline constexpr std::uint16_t kWindowInstances{64};

/** Whether the hook is an operation on a window, with the instance as its first number. */
[[nodiscard]] constexpr bool IsWindow(const HookKind kind) {
    return kind == HookKind::kWindowOpen || kind == HookKind::kWindowUse || kind == HookKind::kWindowClose ||
           kind == HookKind::kWindowDrop || kind == HookKind::kWindowCover;
}

/**
 * Shared registers of the MATH thread at the resolution of the static side: one bit per programmable SFPU constant,
 * starting with LReg[12], then one bit per replay slot. The cells of kSharedRegisters are groups of these bits.
 */
using RegisterSet = std::uint64_t;
inline constexpr std::uint32_t kReplayCells{4};
inline constexpr std::uint32_t kReplayCellSlots{8};
inline constexpr std::uint32_t kReplaySlots{kReplayCells * kReplayCellSlots};
inline constexpr std::uint32_t kSharedConstants{3};
inline constexpr std::uint32_t kRegisterBits{kSharedConstants + kReplaySlots};

/** Returns the registers of the cells in `cells`, which is a mask over kSharedRegisters. */
[[nodiscard]] RegisterSet RegistersOf(std::uint32_t cells);
/** Returns the cell that contains `bit`. */
[[nodiscard]] constexpr std::uint32_t CellOf(const std::uint32_t bit) {
    return bit < kSharedConstants ? bit : kSharedConstants + (bit - kSharedConstants) / kReplayCellSlots;
}
/** Returns the mask of the cells that contain a register of `registers`. */
[[nodiscard]] std::uint32_t CellsOf(RegisterSet registers);

/** First field of the control slots that stand for an unknown instance of a window. */
inline constexpr std::uint16_t kSomeInstance{1};

/** One state variable. Control slots use field 0 for the seat, 1 for the status and 2 for the pending teardown. */
struct Slot {
    std::uint8_t unit{0};
    Bank bank{Bank::kControl};
    std::uint16_t field{0};
    friend auto operator<=>(const Slot&, const Slot&) = default;
};

/** Interns the names of operations and fields. */
class Names {
    std::unordered_map<std::string, std::uint16_t> ids_;
    std::vector<std::string> names_;

public:
    std::uint16_t Intern(const std::string& name);
    [[nodiscard]] const std::string& Get(std::uint16_t id) const { return names_[id]; }
    [[nodiscard]] std::size_t size() const { return names_.size(); }
};

struct UnitFields {
    std::uint8_t unit{0};
    std::vector<std::uint16_t> operands;
};

struct HookArgument {
    Slot slot;
    const llvm::Value* value{nullptr};
};

/** One hook call decoded from the mangled name of its marker. */
struct Hook {
    HookKind kind{HookKind::kConfigure};
    const llvm::Instruction* site{nullptr};
    std::uint16_t operation{0};
    bool needs_teardown{false};
    std::uint16_t window{0};
    std::vector<UnitFields> units;
    std::vector<std::uint16_t> records;
    std::vector<HookArgument> arguments;
    /** Window instance and item count or index, the asserted condition, or the owner of the registers. */
    std::vector<const llvm::Value*> numbers;
    /** Registers that the enclosing function uses or loads whenever it runs. */
    RegisterSet registers{0};
    /** Registers that it may use or load. A violation of such a use is never certain. */
    RegisterSet maybe_registers{0};
};

/** Returns the hook that `call` marks, or nullopt when it calls something else. */
[[nodiscard]] std::optional<Hook> DecodeHook(const llvm::CallBase& call, Names& names);

}  // namespace tt::lint::contract
