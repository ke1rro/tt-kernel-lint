#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/IR/InstrTypes.h"

namespace tt::lint::reference {

/** Supplies every value that an analyzed function does not determine itself. */
class Choices {
public:
    virtual ~Choices() = default;
    /** Returns the result of a volatile load, of an unknown call, or an argument. Only `width` bits are used. */
    [[nodiscard]] virtual std::uint64_t Value(unsigned width) = 0;
    /** Returns a number below `count`, which must not be zero. */
    [[nodiscard]] virtual unsigned Pick(unsigned count) = 0;
};

/** Requirement that a hook places on one state variable. */
enum class Rule : std::uint8_t {
    kSeat,
    kLive,
    kField,
    kSnapshot,
    kDuty,
    kWindow,
    kBalance,
    kAssertion,
    kOwner
};

/** A requirement on one state variable. `subject` is a field, a window instance or a register, depending on the rule.
 */
struct Obligation {
    Rule rule{Rule::kSeat};
    std::uint16_t group{0};
    std::uint32_t subject{0};
    friend auto operator<=>(const Obligation&, const Obligation&) = default;
};

/** Name of an obligation on execution unit `unit`. Seat, liveness and duty have no other subject. */
[[nodiscard]] std::string NameUnitObligation(Rule rule, unsigned unit);
/** Name of an obligation on the operand, snapshot or parameter `field`, given as its qualified C++ name. */
[[nodiscard]] std::string NameFieldObligation(Rule rule, llvm::StringRef field);
/** Name of an obligation on instance `instance` of `window`. */
[[nodiscard]] std::string NameWindowObligation(Rule rule, unsigned window, std::uint32_t instance);
/** Name that stands for any obligation on any instance of `window`. */
[[nodiscard]] std::string NameWholeWindow(unsigned window);
/** Name of the ownership obligation of a register, counted from LReg[12] through the 32 replay slots. */
[[nodiscard]] std::string NameRegisterObligation(std::uint32_t register_index);
[[nodiscard]] std::string NameAssertion();

enum class EventKind : std::uint8_t {
    kThreadInit,
    kConfigure,
    kInit,
    kExecute,
    kUninit,
    kUnsupported,
    kForgetRegisters,
    kOpen,
    kUse,
    kCover,
    kClose,
    kDrop,
    kUseRegisters,
    kLoadRegisters,
    kSilentPush,
    kSilentPop,
    kContractPush,
    kContractPop,
    kAssertion,
    kExit
};

/** Destination of one argument of an event. A discarded argument has no field. */
struct EventField {
    std::optional<std::uint32_t> number;
    bool is_parameter{false};
};

/** One hook as its marker declares it. */
struct Event {
    EventKind kind{EventKind::kConfigure};
    std::uint32_t operation{0};
    bool needs_uninit{false};
    unsigned unit{0};
    unsigned window{0};
    std::vector<unsigned> units;
    std::vector<EventField> fields;
};

/** Numbers the operations and fields that occur in the markers of one function. */
class Vocabulary {
    std::map<std::string, std::uint32_t, std::less<>> operations_;
    std::map<std::string, std::uint32_t, std::less<>> fields_;
    std::vector<std::string> field_names_;
    std::vector<unsigned> field_units_;
    std::vector<bool> is_parameter_;
    std::vector<unsigned> operation_units_;

public:
    std::uint32_t AddOperation(llvm::StringRef name, unsigned unit);
    std::uint32_t AddField(llvm::StringRef name, unsigned unit, bool is_parameter);
    [[nodiscard]] const std::string& FieldName(const std::uint32_t field) const { return field_names_[field]; }
    [[nodiscard]] unsigned FieldUnit(const std::uint32_t field) const { return field_units_[field]; }
    /** Whether `field` belongs to an operation and not to the operands of the unit. */
    [[nodiscard]] bool IsParameter(const std::uint32_t field) const { return is_parameter_[field]; }
    [[nodiscard]] unsigned OperationUnit(const std::uint32_t operation) const { return operation_units_[operation]; }
    [[nodiscard]] std::size_t field_count() const { return field_names_.size(); }
    [[nodiscard]] std::size_t operation_count() const { return operation_units_.size(); }
};

/** Returns the event that `call` marks, or nullopt if its callee is not a marker. Registers names in `vocabulary`. */
[[nodiscard]] std::optional<Event> DecodeMarker(const llvm::CallBase& call, Vocabulary& vocabulary);

inline constexpr unsigned kUnitCount{4};
inline constexpr unsigned kWindowCount{3};
inline constexpr unsigned kSharedConstantCount{3};
inline constexpr unsigned kReplaySlotCount{32};
inline constexpr unsigned kRegisterCount{kSharedConstantCount + kReplaySlotCount};
/** Registers that one bit of a declared register mask stands for. */
[[nodiscard]] std::uint64_t RegistersOfMask(std::uint32_t mask);

/**
 * Concrete state of one thread and the effect of every hook on it.
 *
 * It implements the table in section 4.2 of the formal report. It shares no code with the static analysis, because it
 * is used to find mistakes in that code.
 */
class ProtocolState {
    struct Unit {
        std::optional<std::uint32_t> seat;
        bool is_live{false};
        std::optional<std::uint32_t> duty;
    };
    using Field = std::optional<std::uint32_t>;

    const Vocabulary& vocabulary_;
    llvm::ArrayRef<std::uint32_t> likely_values_;
    std::array<Unit, kUnitCount> units_;
    std::vector<Field> current_;
    std::vector<Field> snapshot_;
    std::vector<Field> parameters_;
    std::array<std::map<std::uint32_t, std::uint32_t>, kWindowCount> held_;
    std::array<Field, kRegisterCount> owners_;
    std::uint32_t silent_{0};
    std::vector<llvm::SmallVector<unsigned, kUnitCount>> scopes_;

    [[nodiscard]] std::uint32_t Held(unsigned window, std::uint32_t instance) const;
    void SetHeld(unsigned window, std::uint32_t instance, std::uint32_t count);
    [[nodiscard]] Field Scramble(Field value, std::uint64_t& seed) const;
    void ResetUnit(unsigned unit);
    void Initialize(const Event& event, llvm::ArrayRef<std::uint32_t> arguments, std::vector<Obligation>& violated);
    void RequireSeated(
        const Event& event, llvm::ArrayRef<std::uint32_t> arguments, std::vector<Obligation>& violated) const;
    void ApplyToWindow(
        const Event& event, llvm::ArrayRef<std::uint32_t> arguments, std::vector<Obligation>& violated);
    void ApplyToRegisters(
        const Event& event, llvm::ArrayRef<std::uint32_t> arguments, std::vector<Obligation>& violated);
    void RequireFinished(std::vector<Obligation>& violated) const;
    [[nodiscard]] bool MayChange(unsigned unit) const;
    void LeaveContract(Choices& choices);

public:
    /** `likely_values` are numbers that an unknown effect should store often. It must outlive the state. */
    ProtocolState(const Vocabulary& vocabulary, llvm::ArrayRef<std::uint32_t> likely_values);

    /** Forgets everything, as at the start of a thread. */
    void Reset();
    /** Whether violations are currently not reported. */
    [[nodiscard]] bool IsSilent() const { return silent_ != 0; }
    /** Whether an enclosing contract replaces the effects of the running function. */
    [[nodiscard]] bool IsCovered() const { return !scopes_.empty(); }
    /** Number of silent zones and contracts that were entered and not left. */
    [[nodiscard]] std::size_t ScopeDepth() const { return silent_ + scopes_.size(); }
    /** Whether an event of kind `kind` has a scope to end. It holds for all events that do not end a scope. */
    [[nodiscard]] bool CanLeave(EventKind kind) const;
    /**
     * Executes one hook and appends the requirements that the state violates to `violated`.
     *
     * `changed_units` are, for a kContractPush, the execution units that the contract allows its function to change.
     * The state must satisfy CanLeave for the event.
     */
    void Apply(
        const Event& event,
        llvm::ArrayRef<std::uint32_t> arguments,
        llvm::ArrayRef<unsigned> changed_units,
        Choices& choices,
        std::vector<Obligation>& violated);
    /** Lets an unknown effect change `unit`. */
    void HavocUnit(unsigned unit, Choices& choices);
    /** Lets an unknown effect change the owner of any register. */
    void HavocRegisters(Choices& choices);
    /** Lets an unknown effect change every unit and window. */
    void HavocUnitsAndWindows(Choices& choices);

    /** Marks register `index` as loaded by `owner`, or by code outside of every contract if there is no owner. */
    void Load(unsigned index, std::optional<std::uint32_t> owner);
    [[nodiscard]] bool IsOwnedBy(unsigned index, std::uint32_t owner) const;
    /** Returns who loaded register `index`, or nullopt if no contract accounts for its content. */
    [[nodiscard]] std::optional<std::uint32_t> OwnerOf(const unsigned index) const { return owners_[index]; }
};

}  // namespace tt::lint::reference
