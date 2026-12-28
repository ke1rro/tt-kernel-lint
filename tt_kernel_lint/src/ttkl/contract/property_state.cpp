#include "ttkl/contract/property_state.hpp"

#include <algorithm>
#include <cassert>

#include "llvm/ADT/STLExtras.h"

namespace tt::lint::contract {
namespace {

struct UnitSlots {
    const UnitFields& unit;
    const std::vector<std::uint32_t>& records;

    [[nodiscard]] Slot Startup() const { return {unit.unit, Bank::kOperand, kStartupField}; }
    [[nodiscard]] Slot Seat() const { return {unit.unit, Bank::kControl, kSeatField}; }
    [[nodiscard]] Slot Live() const { return {unit.unit, Bank::kControl, kStatusField}; }
    [[nodiscard]] Slot Teardown() const { return {unit.unit, Bank::kControl, kTeardownField}; }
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
};

struct OperationSlots : UnitSlots {
    std::uint32_t id;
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

AbstractValue PropertyState::Rest(const SlotGroup group) const {
    const bool is_unknown{((unknown_groups >> static_cast<unsigned>(group)) & 1U) != 0};
    return is_unknown ? AbstractValue::Unknown() : AbstractValue::Unset();
}

AbstractValue PropertyState::Get(const Slot slot) const {
    const auto position{slots.find(slot)};
    return position != slots.end() ? position->second : Rest(GroupOf(slot));
}

void PropertyState::Set(const Slot slot, const AbstractValue value) {
    if (value == Rest(GroupOf(slot))) {
        slots.erase(slot);
    } else {
        slots[slot] = value;
    }
}

void PropertyState::Forget(const SlotGroup group) {
    std::erase_if(slots, [&](const auto& entry) { return GroupOf(entry.first) == group; });
    unknown_groups |= 1U << static_cast<unsigned>(group);
}

void PropertyState::ForgetUnset(const SlotGroup group) {
    using Kind = AbstractValue::Kind;
    std::erase_if(slots, [&](const auto& entry) {
        const auto kind{entry.second.kind};
        return GroupOf(entry.first) == group && (kind == Kind::kUnset || kind == Kind::kUnknown);
    });
    unknown_groups |= 1U << static_cast<unsigned>(group);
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
    assert(silent == other.silent);
    PropertyState result;
    result.silent = silent;
    result.unknown_groups = unknown_groups | other.unknown_groups;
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
    std::erase_if(slots, [&](const auto& entry) { return entry.second == Rest(GroupOf(entry.first)); });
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

constexpr std::uint32_t WindowField(const Window window, const std::uint32_t instance) {
    return static_cast<std::uint32_t>(window) * kWindowInstances + instance;
}

void ApplyWindow(const Hook& hook, const std::vector<AbstractValue>& values, StaticMachine& machine) {
    if (values[0].kind != AbstractValue::Kind::kConstant || values[0].bits >= kWindowInstances) {
        machine.Require(
            Clause::kWindow,
            {kThreadUnit, Bank::kControl, static_cast<std::uint32_t>(hook.window)},
            Truth::kUnknown,
            AbstractValue::Unknown());
        for (std::uint32_t instance{0}; instance < kWindowInstances; ++instance) {
            machine.Forget({kThreadUnit, Bank::kWindow, WindowField(hook.window, instance)});
        }
        return;
    }
    const Slot slot{kThreadUnit, Bank::kWindow, WindowField(hook.window, values[0].bits)};
    if (hook.kind == HookKind::kWindowDrop) {
        Drop(machine, slot);
        return;
    }
    const auto amount{values[1] == AbstractValue::Constant(0) ? AbstractValue::Unset() : values[1]};
    if (hook.kind == HookKind::kWindowOpen) {
        Open(machine, slot, amount);
    } else if (hook.kind == HookKind::kWindowClose) {
        Close(machine, slot, amount);
    } else if (hook.kind == HookKind::kWindowSet) {
        Set(machine, slot, amount);
    } else if (hook.kind == HookKind::kWindowCover) {
        Cover(machine, slot, amount);
    } else {
        Use(machine, slot, values[1]);
    }
}

template <class F>
void ForEachRegister(const RegisterSet registers, const F& f) {
    for (std::uint32_t bit{0}; bit < kSharedRegisters; ++bit) {
        if (((registers >> bit) & 1U) != 0) {
            f(Slot{kThreadUnit, Bank::kRegister, bit}, bit);
        }
    }
}

AbstractValue ContentOf(const RegisterContent& loaded) {
    return loaded.content ? AbstractValue::Constant(*loaded.content) : AbstractValue::Unknown();
}

constexpr Slot ContentSlot(const std::uint32_t bit) { return {kThreadUnit, Bank::kRegisterContent, bit}; }

constexpr bool IsProgrammableConstant(const std::uint32_t bit) { return ((kProgrammableConstants >> bit) & 1U) != 0; }

void ReadAddressMode(const RegisterUse& use, const Slot slot, const bool is_certain, StaticMachine& machine) {
    const auto held{machine.Load(slot)};
    const bool is_resting{slot.field == kFirstAddressMode + kRestingAddressMode};
    auto expected{is_resting ? AbstractValue::Constant(0) : AbstractValue::Unknown()};
    auto holds{is_resting ? StaticMachine::Equal(held, expected) : Not(StaticMachine::IsUnset(held))};
    bool has_expectation{is_resting};
    for (const auto& loaded : use.expected_contents) {
        if (loaded.index == slot.field) {
            const auto content{ContentOf(loaded)};
            const auto is_equal{StaticMachine::Equal(held, content)};
            holds = has_expectation ? Or(holds, is_equal) : is_equal;
            expected = has_expectation ? expected : content;
            has_expectation = true;
        }
    }
    const bool is_decided{has_expectation ? is_certain || holds == Truth::kTrue : is_certain && holds == Truth::kFalse};
    machine.Require(Clause::kAddressMode, slot, is_decided ? holds : Truth::kUnknown, expected);
}

bool HoldsTheOnlyOwnContent(const RegisterUse& use, const std::uint32_t bit, const StaticMachine& machine) {
    const auto is_loaded{[&](const RegisterContent& entry) { return entry.index == bit; }};
    const auto loaded{llvm::find_if(use.expected_contents, is_loaded)};
    return llvm::count_if(use.expected_contents, is_loaded) == 1 &&
           StaticMachine::Equal(machine.Load(ContentSlot(bit)), ContentOf(*loaded)) == Truth::kTrue;
}

AbstractValue LoadedContent(const RegisterUse& use, const std::uint32_t bit) {
    const auto loaded{
        llvm::find_if(use.loaded_contents, [&](const RegisterContent& entry) { return entry.index == bit; })};
    return loaded != use.loaded_contents.end() ? ContentOf(*loaded) : AbstractValue::Unknown();
}

template <class F>
void ForEachLoadedValue(const RegisterUse& use, const RegisterSet registers, const F& f) {
    ForEachRegister(registers, [&](const Slot slot, const std::uint32_t bit) {
        f(slot, bit < kFirstAddressMode ? AbstractValue::Constant(use.owner) : LoadedContent(use, bit));
        if (IsProgrammableConstant(bit)) {
            f(ContentSlot(bit), LoadedContent(use, bit));
        }
    });
}

bool IsRegister(const Slot slot) { return slot.bank == Bank::kRegister || slot.bank == Bank::kRegisterContent; }

void UseRegisters(const RegisterUse& use, StaticMachine& machine) {
    const auto owner{AbstractValue::Constant(use.owner)};
    bool runs_own_content{true};
    ForEachRegister(use.content, [&](const Slot slot, std::uint32_t) {
        runs_own_content &= StaticMachine::Equal(machine.Load(slot), owner) == Truth::kTrue;
    });
    const auto certain_reads{use.read | (runs_own_content ? use.read_by_content : 0)};
    const auto certain_loads{use.loaded | (runs_own_content ? use.loaded_by_content : 0)};
    ForEachRegister(use.Reads(), [&](const Slot slot, const std::uint32_t bit) {
        if (bit >= kFirstAddressMode) {
            ReadAddressMode(use, slot, ((certain_reads >> bit) & 1U) != 0, machine);
            return;
        }
        const auto held{machine.Load(slot)};
        const auto has_reset_value{bit == kFirstProgrammableConstant ? StaticMachine::IsUnset(held) : Truth::kFalse};
        const auto holds{
            HoldsTheOnlyOwnContent(use, bit, machine) ? Truth::kTrue
                                                      : Or(has_reset_value, StaticMachine::Equal(held, owner))};
        const bool is_certain{((certain_reads >> bit) & 1U) != 0};
        machine.Require(Clause::kOwner, slot, is_certain || holds == Truth::kTrue ? holds : Truth::kUnknown, owner);
    });
    ForEachLoadedValue(
        use, certain_loads, [&](const Slot slot, const AbstractValue loaded) { machine.Assign(slot, loaded); });
    ForEachLoadedValue(use, use.Loads() & ~certain_loads, [&](const Slot slot, const AbstractValue loaded) {
        if (machine.Load(slot) != loaded) {
            machine.Forget(slot);
        }
    });
}

Slot SeatOf(const std::uint8_t unit) { return {unit, Bank::kControl, kSeatField}; }

void ForgetOperation(PropertyState& state, const std::uint8_t unit) {
    const Slot teardown{unit, Bank::kControl, kTeardownField};
    const bool is_pending{state.Get(teardown) != AbstractValue::Unset()};
    state.Forget(OperationOf(unit));
    if (!is_pending) {
        state.Set(teardown, AbstractValue::Unset());
    }
}

void ApplyWrite(const Hook& hook, PropertyState& state) {
    const auto& clobber{hook.clobber};
    for (const auto slot : clobber.operands) {
        state.Set(slot, AbstractValue::Unknown());
    }
    for (const auto& [unit, operation] : clobber.operations) {
        if (StaticMachine::Equal(state.Get(SeatOf(unit)), AbstractValue::Constant(operation)) != Truth::kFalse) {
            ForgetOperation(state, unit);
        }
    }
    for (const auto& unit : hook.units) {
        const bool may_be_free{StaticMachine::IsUnset(state.Get(SeatOf(unit.unit))) != Truth::kFalse};
        if (clobber.is_unresolved || (clobber.may_seat && may_be_free)) {
            ForgetOperation(state, unit.unit);
        }
    }
    ForEachRegister(clobber.registers, [&](const Slot slot, const std::uint32_t bit) {
        state.Set(slot, AbstractValue::Unknown());
        if (IsProgrammableConstant(bit)) {
            state.Set(ContentSlot(bit), AbstractValue::Unknown());
        }
    });
}

void ApplyUndescribedFunction(const Hook& hook, PropertyState& state) {
    for (const auto& unit : hook.units) {
        state.ForgetUnset(OperandsOf(unit.unit));
        if (StaticMachine::IsUnset(state.Get(SeatOf(unit.unit))) != Truth::kFalse) {
            ForgetOperation(state, unit.unit);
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
            for (const auto& unit : hook.units) {
                Start(machine, UnitSlots{unit, hook.records});
            }
            [[fallthrough]];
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
        case HookKind::kKeep:
        case HookKind::kWindowUnstated:
        case HookKind::kWindowBase: return;
        case HookKind::kUnsupported: ApplyUndescribedFunction(hook, state); return;
        case HookKind::kWrite: ApplyWrite(hook, state); return;
        case HookKind::kOpaque:
            state.slots.clear();
            state.unknown_groups = kAllSlotGroups;
            return;
        case HookKind::kThreadInit: state = {}; return;
        case HookKind::kSilentPush: state.silent += state.silent < kMaxSilentDepth ? 1 : 0; return;
        case HookKind::kSilentPop: state.silent -= state.silent > 0 ? 1 : 0; return;
        case HookKind::kOperationEnter:
        case HookKind::kOperationLeave: return;
        case HookKind::kRegisterUse: UseRegisters(hook.registers, machine); return;
        case HookKind::kWindowOpen:
        case HookKind::kWindowUse:
        case HookKind::kWindowCover:
        case HookKind::kWindowClose:
        case HookKind::kWindowSet:
        case HookKind::kWindowDrop: ApplyWindow(hook, values, machine); return;
        case HookKind::kAssertion: {
            const auto holds{StaticMachine::Equal(values[0], AbstractValue::Constant(1))};
            machine.Require(Clause::kAssertion, {kThreadUnit, Bank::kRecord, 0}, holds, AbstractValue::Constant(1));
            return;
        }
        case HookKind::kExit:
            for (const auto window : {Window::kDestSection, Window::kUnmatchedSection}) {
                RequireClosed(machine, Slot{kThreadUnit, Bank::kWindow, WindowField(window, 0)});
            }
            for (const auto& unit : hook.units) {
                Exit(machine, UnitSlots{unit, hook.records}, hook.open_operations);
            }
            return;
    }
}

bool MayChange(const Hook& hook, const Slot slot) {
    const bool is_thread_slot{slot.unit == kThreadUnit};
    switch (hook.kind) {
        case HookKind::kConfigure:
        case HookKind::kReconfigure:
            if (slot.bank == Bank::kOperand && slot.field == kStartupField) {
                return hook.kind == HookKind::kConfigure &&
                       llvm::any_of(hook.units, [&](const UnitFields& unit) { return unit.unit == slot.unit; });
            }
            return llvm::any_of(hook.arguments, [&](const HookArgument& argument) { return argument.slot == slot; });
        case HookKind::kInit: return slot.unit == hook.units.front().unit && slot.bank != Bank::kOperand;
        case HookKind::kExecute: return slot == Slot{hook.units.front().unit, Bank::kControl, kStatusField};
        case HookKind::kUninit:
            return slot.unit == hook.units.front().unit && slot.bank == Bank::kControl && slot.field != kSeatField;
        case HookKind::kThreadInit:
        case HookKind::kOpaque: return true;
        case HookKind::kUnsupported: return !is_thread_slot;
        case HookKind::kWindowOpen:
        case HookKind::kWindowClose:
        case HookKind::kWindowSet:
        case HookKind::kWindowDrop:
            return slot.bank == Bank::kWindow &&
                   slot.field / kWindowInstances == static_cast<std::uint32_t>(hook.window);
        case HookKind::kRegisterUse: return IsRegister(slot) && ((hook.registers.Loads() >> slot.field) & 1U) != 0;
        case HookKind::kWrite:
            if (IsRegister(slot)) {
                return ((hook.clobber.registers >> slot.field) & 1U) != 0;
            }
            if (slot.bank == Bank::kOperand) {
                return llvm::is_contained(hook.clobber.operands, slot);
            }
            return !is_thread_slot && (hook.clobber.is_unresolved || hook.clobber.may_seat ||
                                       llvm::any_of(hook.clobber.operations, [&](const auto& operation) {
                                           return operation.first == slot.unit;
                                       }));
        default: return false;
    }
}

}  // namespace tt::lint::contract
