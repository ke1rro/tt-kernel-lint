#pragma once

#include <cstdint>
#include <map>
#include <utility>
#include <vector>

#include "llvm/IR/Value.h"

#include "ttkl/contract/hook.hpp"
#include "ttkl/contract/rules.hpp"

namespace tt::lint::contract {

/**
 * Abstract value of one slot.
 *
 * kUnset stands for "never stated", kConstant for one number, kSymbol for whatever its SSA value last evaluated to,
 * kAtLeast for any count from `bits` up and kUnknown for anything, kUnset included.
 */
struct AbstractValue {
    enum class Kind : std::uint8_t { kUnset, kConstant, kSymbol, kAtLeast, kUnknown };
    Kind kind{Kind::kUnset};
    std::uint32_t bits{0};
    const llvm::Value* symbol{nullptr};

    static AbstractValue Unset() { return {}; }
    static AbstractValue Unknown() { return {Kind::kUnknown, 0, nullptr}; }
    static AbstractValue Constant(const std::uint32_t bits) { return {Kind::kConstant, bits, nullptr}; }
    /** A lower bound of zero carries no information and becomes kUnknown. */
    static AbstractValue AtLeast(const std::uint32_t bits) {
        return bits == 0 ? Unknown() : AbstractValue{Kind::kAtLeast, bits, nullptr};
    }
    static AbstractValue Symbol(const llvm::Value* const symbol) { return {Kind::kSymbol, 0, symbol}; }
    friend auto operator<=>(const AbstractValue&, const AbstractValue&) = default;
};

/** Nested silent zones that a state can count. Deeper nesting keeps the count and marks the state as malformed. */
inline constexpr std::uint8_t kMaxSilentDepth{32};

/** Slots that code without a contract can change together: the operands or the operation of a unit, or the thread. */
enum class SlotGroup : std::uint8_t {};

[[nodiscard]] constexpr SlotGroup OperandsOf(const std::uint8_t unit) { return SlotGroup(2 * unit); }
/** Seat, status, teardown, records and snapshots of `unit`. */
[[nodiscard]] constexpr SlotGroup OperationOf(const std::uint8_t unit) { return SlotGroup(2 * unit + 1); }
inline constexpr SlotGroup kThreadSlots{2 * kThreadUnit};
inline constexpr std::uint16_t kAllSlotGroups{(1U << (2 * kThreadUnit + 1)) - 1};

[[nodiscard]] constexpr SlotGroup GroupOf(const Slot slot) {
    if (slot.unit == kThreadUnit) {
        return kThreadSlots;
    }
    return slot.bank == Bank::kOperand ? OperandsOf(slot.unit) : OperationOf(slot.unit);
}

/** State of every slot of a thread. A slot without an entry is unset, or unknown if its group is in `unknown_groups`.
 */
struct PropertyState {
    std::map<Slot, AbstractValue> slots;
    /** Bit set of SlotGroup. */
    std::uint16_t unknown_groups{0};
    /** Silent zones that are open. States with different depths must stay apart. */
    std::uint8_t silent{0};
    friend auto operator<=>(const PropertyState&, const PropertyState&) = default;

    [[nodiscard]] AbstractValue Get(Slot slot) const;
    void Set(Slot slot, AbstractValue value);
    /** Makes every slot of `group` unknown. */
    void Forget(SlotGroup group);
    /** Makes every slot of `group` unknown that is unset. */
    void ForgetUnset(SlotGroup group);
    /** Replaces every occurrence of `symbol`. */
    void Substitute(const llvm::Value* symbol, AbstractValue replacement);
    /**
     * Pointwise join. Slots that differ become unknown, except windows, which keep the smaller lower bound.
     *
     * @pre `other` has the same silent depth.
     */
    void Join(const PropertyState& other);
    /** Forgets the lower bounds of windows, so that a bound that keeps falling around a loop cannot delay the end. */
    void Widen();

private:
    [[nodiscard]] AbstractValue Rest(SlotGroup group) const;
};

/** One requirement of a hook under one abstract state. */
struct Requirement {
    Clause clause{};
    Slot slot;
    Truth truth{};
    AbstractValue expected;
    AbstractValue actual;
    /** Unknown for an arbitrary iteration, but violated by the last one if the loop runs to its end. */
    bool in_last_iteration{false};
};

/** Decides unsigned comparisons between current SSA values. A side without a symbol is the constant in `bits`. */
class ComparisonOracle {
public:
    virtual ~ComparisonOracle() = default;
    [[nodiscard]] virtual Truth Less(AbstractValue left, AbstractValue right) const = 0;
    /**
     * True when `number` is a loop counter whose value in the last iteration lies outside a window of `held` items.
     * The hook decides whether it is an index or a count.
     */
    [[nodiscard]] virtual bool LeavesWindowInLastIteration(AbstractValue number, AbstractValue held) const = 0;
};

/** Value domain of the static analysis for the rules in rules.hpp. */
class StaticMachine {
    PropertyState& state_;
    const ComparisonOracle& oracle_;
    std::vector<Requirement>* requirements_;

public:
    StaticMachine(PropertyState& state, const ComparisonOracle& oracle, std::vector<Requirement>* const requirements) :
        state_(state), oracle_(oracle), requirements_(requirements) {}

    [[nodiscard]] AbstractValue Load(const Slot slot) const { return state_.Get(slot); }
    void Assign(const Slot slot, const AbstractValue value) { state_.Set(slot, value); }
    void Reset(const Slot slot) { state_.Set(slot, AbstractValue::Unset()); }
    void Forget(const Slot slot) { state_.Set(slot, AbstractValue::Unknown()); }
    static AbstractValue Constant(const std::uint32_t bits) { return AbstractValue::Constant(bits); }
    [[nodiscard]] static Truth Equal(AbstractValue left, AbstractValue right);
    [[nodiscard]] static Truth IsUnset(AbstractValue value);
    [[nodiscard]] Truth Less(AbstractValue left, AbstractValue right) const;
    [[nodiscard]] AbstractValue Maximum(AbstractValue left, AbstractValue right) const;
    [[nodiscard]] AbstractValue Subtract(AbstractValue left, AbstractValue right) const;
    void Require(const Clause clause, const Slot slot, const Truth truth, const AbstractValue expected) {
        if (requirements_ != nullptr) {
            const auto actual{Load(slot)};
            const bool is_last{
                clause == Clause::kWindow && truth == Truth::kUnknown &&
                expected.kind == AbstractValue::Kind::kSymbol && oracle_.LeavesWindowInLastIteration(expected, actual)};
            requirements_->push_back({clause, slot, truth, expected, actual, is_last});
        }
    }
};

/** Applies the rule of `hook` to `state`. `values` holds the evaluated arguments, or numbers, in order. */
void ApplyHook(
    const Hook& hook,
    const std::vector<AbstractValue>& values,
    const ComparisonOracle& oracle,
    PropertyState& state,
    std::vector<Requirement>* requirements);

/** Whether the rule of `hook` can give `slot` a new value or forget its value. */
[[nodiscard]] bool MayChange(const Hook& hook, Slot slot);

}  // namespace tt::lint::contract
