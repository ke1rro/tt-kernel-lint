#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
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
    kOwner,
    kAddressMode,
    kStartup
};

/** A requirement on one state variable. `subject` is a field, a window instance or a register, depending on the rule.
 */
struct Obligation {
    Rule rule{Rule::kSeat};
    std::uint16_t group{0};
    std::uint32_t subject{0};
    friend auto operator<=>(const Obligation&, const Obligation&) = default;
};

/** Name of an obligation on execution unit `unit`. Seat, liveness, duty and startup have no other subject. */
[[nodiscard]] std::string NameUnitObligation(Rule rule, unsigned unit);
/** Name of an obligation on the operand, snapshot or parameter `field`, given as its qualified C++ name. */
[[nodiscard]] std::string NameFieldObligation(Rule rule, llvm::StringRef field);
/** Name of an obligation on instance `instance` of `window`. */
[[nodiscard]] std::string NameWindowObligation(Rule rule, unsigned window, std::uint32_t instance);
/** Name that stands for any obligation on any instance of `window`. */
[[nodiscard]] std::string NameWholeWindow(unsigned window);
/** Name of the ownership obligation of a shared register, numbered as in reference_registers.hpp. */
[[nodiscard]] std::string NameRegisterObligation(std::uint32_t register_index);
/** Name of the obligation on what address mode `mode` holds. */
[[nodiscard]] std::string NameAddressModeObligation(std::uint32_t mode);
[[nodiscard]] std::string NameAssertion();

enum class EventKind : std::uint8_t {
    kThreadInit,
    /** States operands, and starts every execution unit of the thread. */
    kConfigure,
    /** States operands of units that have been started. */
    kReconfigure,
    kInit,
    kExecute,
    kUninit,
    /** A function without a contract, which may configure whatever nobody configured before. */
    kUndescribed,
    /** States a gap in the contracts and changes nothing. */
    kRemark,
    kOpen,
    kUse,
    kCover,
    kClose,
    kDrop,
    /** States how many items are held, whatever was held before. */
    kSet,
    kSilentPush,
    kSilentPop,
    kEnterOperation,
    kLeaveOperation,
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
    /** Number of the operation that a scope belongs to. */
    std::uint32_t owner{0};
    std::vector<EventField> fields;
};

/** Numbers the operations, owners and fields that occur in the markers of one function. */
class Vocabulary {
    std::map<std::string, std::uint32_t, std::less<>> operations_;
    std::map<std::string, std::uint32_t, std::less<>> owners_;
    std::map<std::string, std::uint32_t, std::less<>> fields_;
    std::vector<std::string> field_names_;
    std::vector<unsigned> field_units_;
    std::vector<bool> is_parameter_;
    std::vector<unsigned> operation_units_;
    std::vector<bool> may_stay_open_;

public:
    std::uint32_t AddOperation(llvm::StringRef name, unsigned unit, bool may_stay_open);
    std::uint32_t AddOwner(llvm::StringRef name);
    std::uint32_t AddField(llvm::StringRef name, unsigned unit, bool is_parameter);
    [[nodiscard]] const std::string& FieldName(const std::uint32_t field) const { return field_names_[field]; }
    [[nodiscard]] unsigned FieldUnit(const std::uint32_t field) const { return field_units_[field]; }
    /** Whether `field` belongs to an operation and not to the operands of the unit. */
    [[nodiscard]] bool IsParameter(const std::uint32_t field) const { return is_parameter_[field]; }
    [[nodiscard]] unsigned OperationUnit(const std::uint32_t operation) const { return operation_units_[operation]; }
    /** Whether a kernel may end before `operation` is uninitialized. */
    [[nodiscard]] bool MayStayOpen(const std::uint32_t operation) const { return may_stay_open_[operation]; }
    [[nodiscard]] std::size_t field_count() const { return field_names_.size(); }
    [[nodiscard]] std::size_t operation_count() const { return operation_units_.size(); }
    [[nodiscard]] std::size_t owner_count() const { return owners_.size(); }
};

/** Returns the event that `call` marks, or nullopt if its callee is not a marker. Registers names in `vocabulary`. */
[[nodiscard]] std::optional<Event> DecodeMarker(const llvm::CallBase& call, Vocabulary& vocabulary);

inline constexpr unsigned kUnitCount{4};
inline constexpr unsigned kWindowCount{4};

/** Returns the next number of the generator whose state is `seed`. */
[[nodiscard]] std::uint64_t NextRandom(std::uint64_t& seed);

/**
 * Concrete state of the execution units and windows of one thread, and the effect of every hook on it.
 *
 * It implements the table in section 4.2 of the formal report. Shared registers are in reference_registers.hpp. It
 * shares no code with the static analysis, because it is used to find mistakes in that code.
 */
class ProtocolState {
    struct Unit {
        std::optional<std::uint32_t> seat;
        bool is_live{false};
        std::optional<std::uint32_t> duty;
        bool is_started{false};
    };
    using Field = std::optional<std::uint32_t>;

    const Vocabulary& vocabulary_;
    llvm::ArrayRef<std::uint32_t> likely_values_;
    std::array<Unit, kUnitCount> units_;
    std::vector<Field> current_;
    std::vector<Field> snapshot_;
    std::vector<Field> parameters_;
    std::array<std::map<std::uint32_t, std::uint32_t>, kWindowCount> held_;
    std::uint32_t silent_{0};
    struct Programmed {
        std::set<std::uint32_t> operations;
        std::set<std::uint32_t> fields;
    };
    std::map<std::uint32_t, Programmed> programmed_;

    [[nodiscard]] std::uint32_t Held(unsigned window, std::uint32_t instance) const;
    void SetHeld(unsigned window, std::uint32_t instance, std::uint32_t count);
    [[nodiscard]] Field Scramble(Field value, std::uint64_t& seed) const;
    void ResetUnit(unsigned unit);
    void Initialize(const Event& event, llvm::ArrayRef<std::uint32_t> arguments, std::vector<Obligation>& violated);
    void RequireSeated(
        const Event& event, llvm::ArrayRef<std::uint32_t> arguments, std::vector<Obligation>& violated) const;
    void ApplyToWindow(const Event& event, llvm::ArrayRef<std::uint32_t> arguments, std::vector<Obligation>& violated);
    void RequireFinished(std::vector<Obligation>& violated) const;
    void HavocOperation(unsigned unit, std::uint64_t& seed);
    void HavocUnit(unsigned unit, Choices& choices);

public:
    /** `likely_values` are numbers that an unknown effect should store often. It must outlive the state. */
    ProtocolState(const Vocabulary& vocabulary, llvm::ArrayRef<std::uint32_t> likely_values);

    /** Forgets everything, as at the start of a thread. */
    void Reset();
    /** Whether violations are currently not reported. */
    [[nodiscard]] bool IsSilent() const { return silent_ != 0; }
    /** Number of silent zones that were entered and not left. */
    [[nodiscard]] std::uint32_t SilentDepth() const { return silent_; }
    /**
     * Executes one hook and appends the requirements that the state violates to `violated`.
     *
     * A kSilentPop needs an open silent zone. Operation scopes have no effect here. Use HavocUnset for kUndescribed.
     */
    void Apply(const Event& event, llvm::ArrayRef<std::uint32_t> arguments, std::vector<Obligation>& violated);
    /** Lets an unknown effect change every unit and window. */
    void Havoc(Choices& choices);
    /** Lets a function without a contract state what is unset, start units, and seat operations on units without one.
     */
    void HavocUnset(Choices& choices);
    /** Remembers that a function which reports `event` writes configuration word `address`. */
    void Program(std::uint32_t address, const Event& event);
    /** Lets a function that reports nothing change whatever depends on configuration word `address`. */
    void Overwrite(std::uint32_t address, Choices& choices);
    /** Lets a function that reports nothing program the macro-operation expander for an operation of its own. */
    void ProgramUnseated(Choices& choices);
};

}  // namespace tt::lint::reference
