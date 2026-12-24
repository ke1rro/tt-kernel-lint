#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "llvm/IR/InstrTypes.h"

namespace tt::lint::contract {

enum class HookKind : std::uint8_t {
    kConfigure,
    kReconfigure,
    kInit,
    kExecute,
    kUninit,
    /** The enclosing function reports that it has no contract. */
    kUnsupported,
    kThreadInit,
    kSilentPush,
    kSilentPop,
    kWindowOpen,
    kWindowUse,
    kWindowCover,
    kWindowClose,
    kWindowDrop,
    /** The enclosing function addresses a buffer without saying which tiles. */
    kWindowUnstated,
    /** Entry of a function that relies on shared registers. */
    kOperationEnter,
    /** Exit of a function that loads shared registers. */
    kOperationLeave,
    kAssertion,
    /** A write to persistent state that no enclosing function reports. */
    kWrite,
    /** A call that may run any hook. It leaves nothing known, windows included. */
    kOpaque,
    kExit,
};

/** Groups of slots. Windows and registers belong to the thread, the other groups to one execution unit. */
enum class Bank : std::uint8_t { kControl, kOperand, kSnapshot, kRecord, kWindow, kRegister };

inline constexpr std::uint8_t kExecutionUnits{4};
/** Unit of the slots that belong to the thread. */
inline constexpr std::uint8_t kThreadUnit{kExecutionUnits};

/** Fields of the control slots of an execution unit. */
inline constexpr std::uint32_t kSeatField{0};
inline constexpr std::uint32_t kStatusField{1};
inline constexpr std::uint32_t kTeardownField{2};

/** Resources of which a thread may use a number of items until it gives them back. */
enum class Window : std::uint8_t {
    /** Tiles of the acquired section of the destination register. */
    kDestSection,
    /** Tiles of a circular buffer that the thread waited for. */
    kReadableTiles,
    /** Tiles of a circular buffer that the thread reserved. */
    kWritableTiles,
};
inline constexpr std::uint32_t kWindowKinds{3};
/** Circular buffers of a core. Window slots number their field `kind * kWindowInstances + instance`. */
inline constexpr std::uint32_t kWindowInstances{64};

/** Whether the hook is an operation on a window, with the instance as its first number. */
[[nodiscard]] constexpr bool IsWindow(const HookKind kind) noexcept {
    return kind >= HookKind::kWindowOpen && kind <= HookKind::kWindowDrop;
}

/** Whether the hook states what its enclosing function does to the configuration of an execution unit. */
[[nodiscard]] constexpr bool IsConfigurationReport(const HookKind kind) noexcept { return kind <= HookKind::kUninit; }

/**
 * Registers of the MATH thread that one operation loads and later calls of it rely on. The low bits stand for the
 * destinations of SFPCONFIG: 0 to 8 configure SFPLOADMACRO and 11 to 14 are the programmable constants. The bits from
 * kFirstReplayRegister stand for the slots of the replay buffer.
 */
using RegisterSet = std::uint64_t;
inline constexpr std::uint32_t kFirstProgrammableConstant{11};
inline constexpr std::uint32_t kFirstReplayRegister{16};
inline constexpr std::uint32_t kReplaySlots{32};
inline constexpr std::uint32_t kSharedRegisters{kFirstReplayRegister + kReplaySlots};
inline constexpr RegisterSet kSharedSfpuRegisters{0x79ff};
inline constexpr RegisterSet kSharedReplaySlots{((RegisterSet{1} << kReplaySlots) - 1) << kFirstReplayRegister};
inline constexpr RegisterSet kAllSharedRegisters{kSharedSfpuRegisters | kSharedReplaySlots};

/** One state variable. */
struct Slot {
    std::uint8_t unit{0};
    Bank bank{Bank::kControl};
    std::uint32_t field{0};
    friend auto operator<=>(const Slot&, const Slot&) = default;
};

/** Interns the names of operations, fields and owners. */
class Names {
    std::unordered_map<std::string, std::uint32_t> ids_;
    std::vector<std::string> names_;

public:
    /** Returns the same number for equal names. Different names never share a number. */
    std::uint32_t Intern(const std::string& name);
    [[nodiscard]] const std::string& Get(const std::uint32_t id) const { return names_[id]; }
};

/** The operand fields that describe the configuration of one execution unit. */
struct UnitFields {
    std::uint8_t unit{0};
    std::vector<std::uint32_t> operands;
};

struct HookArgument {
    Slot slot;
    const llvm::Value* value{nullptr};
};

/** State that a write outside every report may change. */
struct Clobber {
    std::vector<Slot> operands;
    /** Operations whose initialization programs a bit that the write changes, as pairs of unit and operation. */
    std::vector<std::pair<std::uint8_t, std::uint32_t>> operations;
    RegisterSet registers{0};
    /** The write may initialize an operation that no hook seated. */
    bool may_seat{false};
    /** The write could not be decoded, or no contract describes all bits that it changes. */
    bool is_uncovered{false};
    /** The write could not be decoded, so it may change everything that instructions can change. */
    bool is_unresolved{false};

    [[nodiscard]] bool HasEffect() const {
        return !operands.empty() || !operations.empty() || registers != 0 || may_seat || is_uncovered || is_unresolved;
    }

    void Merge(const Clobber& other) {
        operands.insert(operands.end(), other.operands.begin(), other.operands.end());
        operations.insert(operations.end(), other.operations.begin(), other.operations.end());
        registers |= other.registers;
        may_seat |= other.may_seat;
        is_uncovered |= other.is_uncovered;
        is_unresolved |= other.is_unresolved;
    }
};

/** One hook call decoded from the mangled name of its marker, or an effect that the analyzer adds. */
struct Hook {
    HookKind kind{HookKind::kConfigure};
    const llvm::Instruction* site{nullptr};
    /** Interned operation of the lifecycle hooks. */
    std::uint32_t operation{0};
    bool needs_teardown{false};
    Window window{Window::kDestSection};
    std::vector<UnitFields> units;
    std::vector<std::uint32_t> records;
    std::vector<HookArgument> arguments;
    /** Window instance and item count or index, or the asserted condition. */
    std::vector<const llvm::Value*> numbers;
    /** Interned owner of the registers that an operation scope uses or loads. */
    std::uint32_t owner{0};
    /** Registers that the scope uses or loads whenever it runs. */
    RegisterSet registers{0};
    /** Registers that it may use or load. A violation of such a use is never certain. */
    RegisterSet maybe_registers{0};
    /** Set for kWrite. */
    Clobber clobber;
};

/** Returns the hook that `call` marks, or nullopt when it calls something else. */
[[nodiscard]] std::optional<Hook> DecodeHook(const llvm::CallBase& call, Names& names);

/** Returns true if `call` marks an assertion of the library. Its first operand is the asserted condition. */
[[nodiscard]] bool IsAssertion(const llvm::CallBase& call);

}  // namespace tt::lint::contract
