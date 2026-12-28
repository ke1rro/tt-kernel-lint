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
    /** Operand fields that the enclosing function writes but leaves as they were for its callers. */
    kKeep,
    /** The enclosing function reports that it has no contract. */
    kUnsupported,
    kThreadInit,
    kSilentPush,
    kSilentPop,
    kWindowOpen,
    kWindowUse,
    kWindowCover,
    kWindowClose,
    /** States how many items the window holds now. */
    kWindowSet,
    kWindowDrop,
    /** The enclosing function addresses a buffer without saying which tiles. */
    kWindowUnstated,
    /** The caller of the enclosing function addresses the items of the window relative to this one. */
    kWindowBase,
    /** Entry of a function that uses shared registers. */
    kOperationEnter,
    /** Exit of a function that uses shared registers. */
    kOperationLeave,
    /** An instruction that reads or loads shared registers for the operation around it. */
    kRegisterUse,
    kAssertion,
    /** A write to persistent state that no enclosing function reports. */
    kWrite,
    /** A call that may run any hook. It leaves nothing known, windows included. */
    kOpaque,
    kExit,
};

/** Groups of slots. Windows and registers belong to the thread, the other groups to one execution unit. */
enum class Bank : std::uint8_t { kControl, kOperand, kSnapshot, kRecord, kWindow, kRegister, kRegisterContent };

inline constexpr std::uint8_t kExecutionUnits{4};
/** Unit of the slots that belong to the thread. */
inline constexpr std::uint8_t kThreadUnit{kExecutionUnits};

/** Fields of the control slots of an execution unit. */
inline constexpr std::uint32_t kSeatField{0};
inline constexpr std::uint32_t kStatusField{1};
inline constexpr std::uint32_t kTeardownField{2};

/** Operand of each unit that is set once the kernel has configured the unit from scratch. */
inline constexpr std::uint32_t kStartupField{~0U};

/** Resources of which a thread may use a number of items until it gives them back. */
enum class Window : std::uint8_t {
    /** Tiles of the acquired section of the destination register. */
    kDestSection,
    /** Tiles of a circular buffer that the thread waited for. */
    kReadableTiles,
    /** Tiles of a circular buffer that the thread reserved. */
    kWritableTiles,
    /** Sections of the destination register that the other thread ended and this one did not. */
    kUnmatchedSection,
};
inline constexpr std::uint32_t kWindowKinds{4};
/** Circular buffers of a core. Window slots number their field `kind * kWindowInstances + instance`. */
inline constexpr std::uint32_t kWindowInstances{64};

/** Whether the hook is an operation on a window, with the instance as its first number. */
[[nodiscard]] constexpr bool IsWindow(const HookKind kind) noexcept {
    return kind >= HookKind::kWindowOpen && kind <= HookKind::kWindowDrop;
}

/** Whether the hook states what its enclosing function does to the configuration of an execution unit. */
[[nodiscard]] constexpr bool IsConfigurationReport(const HookKind kind) noexcept { return kind <= HookKind::kKeep; }

/**
 * Registers of the MATH thread that one operation loads and later calls of it rely on. The low bits stand for the
 * destinations of SFPCONFIG: 0 to 8 configure SFPLOADMACRO and 11 to 14 are the programmable constants. The bits from
 * kFirstReplayRegister stand for the slots of the replay buffer, the bits from kFirstDataRegister for the data
 * registers LReg[0] to LReg[7] of the SFPU, and the bits from kFirstAddressMode for the address modes. Only the modes 4
 * to 7 are shared, because the initialization of an FPU operation programs the lower ones. What counts for an address
 * mode is its content and not the operation that loaded it. A programmable constant may come from another operation if
 * it holds the only value that the reader itself loads into it anywhere in the thread.
 */
using RegisterSet = std::uint64_t;
inline constexpr std::uint32_t kFirstProgrammableConstant{11};
inline constexpr std::uint32_t kLastProgrammableConstant{14};
inline constexpr std::uint32_t kFirstReplayRegister{16};
inline constexpr std::uint32_t kReplaySlots{32};
inline constexpr std::uint32_t kFirstDataRegister{kFirstReplayRegister + kReplaySlots};
inline constexpr std::uint32_t kDataRegisters{8};
inline constexpr std::uint32_t kFirstAddressMode{kFirstDataRegister + kDataRegisters};
inline constexpr std::uint32_t kAddressModes{8};
inline constexpr std::uint32_t kSharedRegisters{kFirstAddressMode + kAddressModes};
inline constexpr RegisterSet kSharedSfpuRegisters{0x79ff};
inline constexpr RegisterSet kSharedReplaySlots{((RegisterSet{1} << kReplaySlots) - 1) << kFirstReplayRegister};
inline constexpr RegisterSet kSharedDataRegisters{((RegisterSet{1} << kDataRegisters) - 1) << kFirstDataRegister};
inline constexpr RegisterSet kSharedAddressModes{RegisterSet{0xf0} << kFirstAddressMode};
inline constexpr RegisterSet kProgrammableConstants{RegisterSet{0xf} << kFirstProgrammableConstant};
/** Registers whose content matters. */
inline constexpr RegisterSet kContentRegisters{kProgrammableConstants | kSharedAddressModes};
inline constexpr RegisterSet kAllSharedRegisters{
    kSharedSfpuRegisters | kSharedReplaySlots | kSharedDataRegisters | kSharedAddressModes};

/**
 * The mode that the initialization of almost every SFPU operation sets to zero. Any code may use it with that content,
 * whichever operation loaded it. At the start of a kernel it holds what the previous kernel on the core left.
 */
inline constexpr std::uint32_t kRestingAddressMode{7};

/** Stands for instructions outside every operation. They may only use address modes. */
inline constexpr std::uint32_t kNoOwner{~0U};

/** What one of kContentRegisters holds, or nullopt if that is not known. */
struct RegisterContent {
    /** Position of the register in a RegisterSet. */
    std::uint32_t index{0};
    std::optional<std::uint32_t> content;
    friend auto operator<=>(const RegisterContent&, const RegisterContent&) = default;
};

/** What an instruction does to shared registers on behalf of the operation that runs it. */
struct RegisterUse {
    /** Interned operation, with its template arguments, or kNoOwner. */
    std::uint32_t owner{0};
    /** Registers that it reads, so that the last load of them must come from the same owner. */
    RegisterSet read{0};
    /** Registers that it may read. A violation of such a read is never certain. */
    RegisterSet maybe_read{0};
    /** Registers that it loads after it has read. */
    RegisterSet loaded{0};
    /** Registers that it may load after it has read. */
    RegisterSet maybe_loaded{0};
    /** Replay slots and sequences whose content it runs. */
    RegisterSet content{0};
    /** Registers that the content reads and loads if the owner loaded all of `content`. Otherwise it may do so. */
    RegisterSet read_by_content{0};
    RegisterSet loaded_by_content{0};
    /**
     * Everything that the owner loads anywhere in the thread into those of kContentRegisters that it reads here,
     * without duplicates. A register without an entry relies on another operation.
     */
    std::vector<RegisterContent> expected_contents;
    /** What it loads into kContentRegisters. The content of the others in `loaded` is not known. */
    std::vector<RegisterContent> loaded_contents;

    /** Returns every register that it can read. */
    [[nodiscard]] constexpr RegisterSet Reads() const noexcept { return read | maybe_read | read_by_content; }
    /** Returns every register that it can load. */
    [[nodiscard]] constexpr RegisterSet Loads() const noexcept { return loaded | maybe_loaded | loaded_by_content; }
};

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
    /** The write happens outside of the library functions that start the units. */
    bool is_outside_startup{false};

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
        is_outside_startup |= other.is_outside_startup;
    }
};

/** One hook call decoded from the mangled name of its marker, or an effect that the analyzer adds. */
struct Hook {
    HookKind kind{HookKind::kConfigure};
    const llvm::Instruction* site{nullptr};
    /** Interned operation of the lifecycle hooks. */
    std::uint32_t operation{0};
    bool needs_teardown{false};
    /** Whether the kernel may end before the operation is uninitialized. */
    bool may_stay_open{false};
    /** Operations of the thread that may stay open. Set for kExit. */
    std::vector<std::uint32_t> open_operations;
    Window window{Window::kDestSection};
    std::vector<UnitFields> units;
    std::vector<std::uint32_t> records;
    std::vector<HookArgument> arguments;
    /** Window instance and item count or index, or the asserted condition. */
    std::vector<const llvm::Value*> numbers;
    /** Set for kRegisterUse. The borders of an operation scope set only the owner. */
    RegisterUse registers;
    /** Set for kWrite. */
    Clobber clobber;
};

/** Returns the hook that `call` marks, or nullopt when it calls something else. */
[[nodiscard]] std::optional<Hook> DecodeHook(const llvm::CallBase& call, Names& names);

/** Returns the number of the operation that the marker type `owner` names, or nullopt if it is not an owner. */
[[nodiscard]] std::optional<std::uint32_t> OperationOfOwner(llvm::StringRef owner);

/** Returns true if `call` marks an assertion of the library. Its first operand is the asserted condition. */
[[nodiscard]] bool IsAssertion(const llvm::CallBase& call);

}  // namespace tt::lint::contract
