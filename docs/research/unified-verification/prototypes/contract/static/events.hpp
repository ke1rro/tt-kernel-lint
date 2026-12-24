#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "llvm/IR/InstrTypes.h"

namespace ttc {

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
    /** Window instance and item count or index, or the asserted condition. */
    std::vector<const llvm::Value*> numbers;
};

/** Returns the hook that `call` marks, or nullopt when it calls something else. */
[[nodiscard]] std::optional<Hook> DecodeHook(const llvm::CallBase& call, Names& names);

}  // namespace ttc
