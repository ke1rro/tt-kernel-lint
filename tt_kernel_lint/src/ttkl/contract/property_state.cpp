#include "ttkl/contract/property_state.hpp"

#include <algorithm>

#include "ttkl/contract/shared_state.hpp"

namespace tt::lint::contract {
namespace {

struct UnitSlots {
    const UnitFields& unit;
    const std::vector<std::uint16_t>& records;

    [[nodiscard]] Slot Seat() const { return {unit.unit, Bank::kControl, 0}; }
    [[nodiscard]] Slot Live() const { return {unit.unit, Bank::kControl, 1}; }
    [[nodiscard]] Slot Teardown() const { return {unit.unit, Bank::kControl, 2}; }
    template <class F>
    void ForEachRecord(const F& f) const {
        for (const auto field : records) {
            f(Slot{unit.unit, Bank::kRecord, field});
        }
    }
    template <class F>
    void ForEachSnapshot(const F& f) const {
        for (const auto field : unit.operands) {
            f(Slot{unit.unit, Bank::kSnapshot, field}, Slot{unit.unit, Bank::kOperand, field});
        }
    }
    template <class F>
    void ForEachSlot(const F& f) const {
        f(Seat());
        f(Live());
        f(Teardown());
        ForEachSnapshot([&](const Slot snapshot, const Slot operand) {
            f(snapshot);
            f(operand);
        });
    }
};

struct OperationSlots : UnitSlots {
    std::uint16_t id;
    bool needs_teardown;

    [[nodiscard]] std::uint32_t Id() const { return id; }
    [[nodiscard]] bool NeedsTeardown() const { return needs_teardown; }
    [[nodiscard]] static Slot Recorded(const Slot slot) {
        return slot.bank == Bank::kOperand ? Slot{slot.unit, Bank::kSnapshot, slot.field} : slot;
    }
};

std::uint32_t LowerBound(const AbstractValue value) {
    using Kind = AbstractValue::Kind;
    return value.kind == Kind::kConstant || value.kind == Kind::kAtLeast ? value.bits : 0;
}

AbstractValue Count(const std::uint32_t bits) {
    return bits == 0 ? AbstractValue::Unset() : AbstractValue::Constant(bits);
}

struct StatedArguments {
    const Hook& hook;
    const std::vector<AbstractValue>& values;
    template <class F>
    void ForEach(const F& f) const {
        for (std::size_t i{0}; i < values.size(); ++i) {
            f(hook.arguments[i].slot, values[i]);
        }
    }
};

}  // namespace

AbstractValue PropertyState::Get(const Slot slot) const {
    if (const auto position{slots.find(slot)}; position != slots.end()) {
        return position->second;
    }
    return ((unknown_units >> slot.unit) & 1) != 0 ? AbstractValue::Unknown() : AbstractValue::Unset();
}

void PropertyState::Set(const Slot slot, const AbstractValue value) {
    const auto fallback{((unknown_units >> slot.unit) & 1) != 0 ? AbstractValue::Unknown() : AbstractValue::Unset()};
    if (value == fallback) {
        slots.erase(slot);
    } else {
        slots[slot] = value;
    }
}

void PropertyState::Substitute(const llvm::Value* const symbol, const AbstractValue replacement) {
    std::vector<Slot> stale;
    for (const auto& [slot, value] : slots) {
        if (value.symbol == symbol) {
            stale.push_back(slot);
        }
    }
    for (const auto slot : stale) {
        Set(slot, replacement);
    }
}

void PropertyState::Join(const PropertyState& other) {
    PropertyState result;
    result.silent = silent;
    result.covered = covered;
    result.unknown_units = unknown_units | other.unknown_units;
    const auto add{[&](const Slot slot) {
        const auto left{Get(slot)};
        const auto right{other.Get(slot)};
        if (left == right) {
            result.Set(slot, left);
        } else if (slot.bank == Bank::kWindow) {
            result.Set(slot, AbstractValue::AtLeast(std::min(LowerBound(left), LowerBound(right))));
        } else {
            result.Set(slot, AbstractValue::Unknown());
        }
    }};
    for (const auto& entry : slots) {
        add(entry.first);
    }
    for (const auto& entry : other.slots) {
        add(entry.first);
    }
    *this = std::move(result);
}

void PropertyState::Widen() {
    for (auto& [slot, value] : slots) {
        if (value.kind == AbstractValue::Kind::kAtLeast) {
            value = AbstractValue::Unknown();
        }
    }
    std::erase_if(slots, [&](const auto& entry) {
        return entry.second == AbstractValue::Unknown() && ((unknown_units >> entry.first.unit) & 1) != 0;
    });
}

Truth StaticMachine::Equal(const AbstractValue left, const AbstractValue right) {
    using Kind = AbstractValue::Kind;
    const auto is_open{
        [](const AbstractValue value) { return value.kind == Kind::kUnknown || value.kind == Kind::kAtLeast; }};
    if (is_open(left) || is_open(right)) {
        return Truth::kUnknown;
    }
    if (left.kind == Kind::kUnset || right.kind == Kind::kUnset) {
        return Truth::kFalse;
    }
    if (left.kind == right.kind) {
        if (left == right) {
            return Truth::kTrue;
        }
        return left.kind == Kind::kConstant ? Truth::kFalse : Truth::kUnknown;
    }
    return Truth::kUnknown;
}

Truth StaticMachine::Less(AbstractValue left, AbstractValue right) const {
    using Kind = AbstractValue::Kind;
    if (right.kind == Kind::kUnset) {
        return Truth::kFalse;
    }
    if (left.kind == Kind::kUnset) {
        left = AbstractValue::Constant(0);
    }
    if (left.kind == Kind::kUnknown || right.kind == Kind::kUnknown) {
        return Truth::kUnknown;
    }
    if (left.kind == Kind::kConstant && right.kind == Kind::kConstant) {
        return left.bits < right.bits ? Truth::kTrue : Truth::kFalse;
    }
    if (right.kind == Kind::kAtLeast) {
        right.kind = Kind::kConstant;
        return left.kind != Kind::kAtLeast && Less(left, right) == Truth::kTrue ? Truth::kTrue : Truth::kUnknown;
    }
    if (left.kind == Kind::kAtLeast) {
        left.kind = Kind::kConstant;
        return Less(left, right) == Truth::kFalse ? Truth::kFalse : Truth::kUnknown;
    }
    return left == right ? Truth::kFalse : oracle_.Less(left, right);
}

AbstractValue StaticMachine::Maximum(const AbstractValue left, const AbstractValue right) const {
    if (left.kind == AbstractValue::Kind::kUnset) {
        return right;
    }
    if (const auto less{Less(left, right)}; less != Truth::kUnknown) {
        return less == Truth::kTrue ? right : left;
    }
    return AbstractValue::AtLeast(std::max(LowerBound(left), LowerBound(right)));
}

AbstractValue StaticMachine::Subtract(const AbstractValue left, const AbstractValue right) const {
    using Kind = AbstractValue::Kind;
    if (left == right && left.kind != Kind::kUnknown && left.kind != Kind::kAtLeast) {
        return AbstractValue::Unset();
    }
    if (left.kind == Kind::kUnset || right.kind == Kind::kUnset) {
        return left;
    }
    if (right.kind != Kind::kConstant) {
        return AbstractValue::Unknown();
    }
    const std::uint32_t bound{LowerBound(left)};
    const std::uint32_t rest{bound < right.bits ? 0 : bound - right.bits};
    return left.kind == Kind::kConstant ? Count(rest) : AbstractValue::AtLeast(rest);
}

Truth StaticMachine::IsUnset(const AbstractValue value) {
    if (value.kind == AbstractValue::Kind::kUnknown) {
        return Truth::kUnknown;
    }
    return value.kind == AbstractValue::Kind::kUnset ? Truth::kTrue : Truth::kFalse;
}

namespace {

void ApplyWindow(
    const Hook& hook, const std::vector<AbstractValue>& values, StaticMachine& machine, PropertyState& state) {
    const auto first{static_cast<std::uint16_t>(hook.window * kWindowInstances)};
    if (values[0].kind != AbstractValue::Kind::kConstant || values[0].bits >= kWindowInstances) {
        machine.Require(
            Clause::kWindow,
            {kWindowUnit, Bank::kControl, static_cast<std::uint16_t>(kSomeInstance + hook.window)},
            Truth::kUnknown,
            AbstractValue::Unknown());
        for (std::uint16_t instance{0}; instance < kWindowInstances; ++instance) {
            state.Set(
                {kWindowUnit, Bank::kWindow, static_cast<std::uint16_t>(first + instance)}, AbstractValue::Unknown());
        }
        return;
    }
    const Slot slot{kWindowUnit, Bank::kWindow, static_cast<std::uint16_t>(first + values[0].bits)};
    if (hook.kind == HookKind::kWindowDrop) {
        Drop(machine, slot);
        return;
    }
    const auto amount{values[1] == AbstractValue::Constant(0) ? AbstractValue::Unset() : values[1]};
    if (hook.kind == HookKind::kWindowOpen) {
        Open(machine, slot, amount);
    } else if (hook.kind == HookKind::kWindowClose) {
        Close(machine, slot, amount);
    } else if (hook.kind == HookKind::kWindowCover) {
        Cover(machine, slot, amount);
    } else {
        Use(machine, slot, values[1]);
    }
}

void ApplyRegisters(
    const Hook& hook, const std::vector<AbstractValue>& values, StaticMachine& machine, const PropertyState& state) {
    if (state.covered != 0) {
        return;
    }
    for (std::uint16_t bit{0}; bit < kRegisterBits; ++bit) {
        const Slot slot{kWindowUnit, Bank::kRegister, bit};
        const bool is_certain{((hook.registers >> bit) & 1U) != 0};
        const bool is_possible{((hook.maybe_registers >> bit) & 1U) != 0};
        if (hook.kind == HookKind::kRegistersUse) {
            if (is_certain || (is_possible && StaticMachine::Equal(machine.Load(slot), values[0]) == Truth::kTrue)) {
                RequireOwner(machine, slot, values[0]);
            } else if (is_possible) {
                machine.Require(Clause::kOwner, slot, Truth::kUnknown, values[0]);
            }
        } else if (hook.kind == HookKind::kRegistersForget || is_possible) {
            machine.Forget(slot);
        } else if (is_certain) {
            Claim(machine, slot, values[0]);
        }
    }
}

}  // namespace

void ApplyHook(
    const Hook& hook,
    const std::vector<AbstractValue>& values,
    const ComparisonOracle& oracle,
    PropertyState& state,
    std::vector<Requirement>* const requirements) {
    StaticMachine machine{state, oracle, requirements};
    const StatedArguments arguments{hook, values};
    switch (hook.kind) {
        case HookKind::kConfigure:
        case HookKind::kReconfigure: Configure(machine, arguments); return;
        case HookKind::kInit:
        case HookKind::kExecute:
        case HookKind::kUninit: {
            const OperationSlots operation{{hook.units.front(), hook.records}, hook.operation, hook.needs_teardown};
            if (hook.kind == HookKind::kInit) {
                Init(machine, operation, arguments);
            } else if (hook.kind == HookKind::kExecute) {
                Execute(machine, operation, arguments);
            } else {
                Uninit(machine, operation, arguments);
            }
            return;
        }
        case HookKind::kUnsupported:
            if (state.covered != 0) {
                return;
            }
            for (const auto& unit : hook.units) {
                std::erase_if(state.slots, [&](const auto& entry) { return entry.first.unit == unit.unit; });
                state.unknown_units |= static_cast<std::uint8_t>(1U << unit.unit);
                Havoc(machine, UnitSlots{unit, hook.records});
            }
            return;
        case HookKind::kOpaque:
            state.slots.clear();
            state.unknown_units = static_cast<std::uint8_t>((1U << (kWindowUnit + 1)) - 1);
            return;
        case HookKind::kThreadInit: state = {}; return;
        case HookKind::kSilentPush: ++state.silent; return;
        case HookKind::kSilentPop: --state.silent; return;
        case HookKind::kContractPush: ++state.covered; return;
        case HookKind::kContractPop: --state.covered; return;
        case HookKind::kRegistersUse:
        case HookKind::kRegistersLoad:
        case HookKind::kRegistersForget: ApplyRegisters(hook, values, machine, state); return;
        case HookKind::kWindowOpen:
        case HookKind::kWindowUse:
        case HookKind::kWindowClose:
        case HookKind::kWindowCover:
        case HookKind::kWindowDrop: ApplyWindow(hook, values, machine, state); return;
        case HookKind::kAssertion: {
            const auto holds{StaticMachine::Equal(values[0], AbstractValue::Constant(1))};
            machine.Require(Clause::kAssertion, {kWindowUnit, Bank::kControl, 0}, holds, AbstractValue::Constant(1));
            return;
        }
        case HookKind::kExit:
            RequireClosed(
                machine,
                Slot{kWindowUnit, Bank::kWindow, static_cast<std::uint16_t>(DestSection::kId * kWindowInstances)});
            for (const auto& unit : hook.units) {
                Exit(machine, UnitSlots{unit, hook.records});
            }
            return;
    }
}

}  // namespace tt::lint::contract
