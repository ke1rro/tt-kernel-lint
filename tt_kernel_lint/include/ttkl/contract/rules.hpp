#pragma once

#include <cstdint>

namespace tt::lint::contract {

/** Three-valued result of a requirement. kUnknown means the domain cannot decide it. */
enum class Truth : std::uint8_t { kFalse, kTrue, kUnknown };

/** Kleene conjunction. */
constexpr Truth And(const Truth left, const Truth right) {
    if (left == Truth::kFalse || right == Truth::kFalse) {
        return Truth::kFalse;
    }
    return left == Truth::kTrue && right == Truth::kTrue ? Truth::kTrue : Truth::kUnknown;
}

/** Kleene disjunction. */
constexpr Truth Or(const Truth left, const Truth right) {
    if (left == Truth::kTrue || right == Truth::kTrue) {
        return Truth::kTrue;
    }
    return left == Truth::kFalse && right == Truth::kFalse ? Truth::kFalse : Truth::kUnknown;
}

/** Kleene negation. */
constexpr Truth Not(const Truth value) {
    if (value == Truth::kUnknown) {
        return value;
    }
    return value == Truth::kTrue ? Truth::kFalse : Truth::kTrue;
}

/** Lifecycle of the operation seated on an execution unit. */
enum class Status : std::uint8_t { kInitialized = 1, kExecuted = 2, kUninitialized = 3 };

/** The requirement that a verdict refers to. */
enum class Clause : std::uint8_t {
    kSeat = 1,
    kLive = 2,
    kField = 3,
    kSnapshot = 4,
    kTeardown = 5,
    kWindow = 6,
    kBalance = 7,
    kAssertion = 8,
    kOwner = 9,
    kAddressMode = 10,
    kStartup = 11
};

/**
 * Transition rules of the LLK lifecycle, written once for every backend.
 *
 * A `Machine` supplies the value domain and the state:
 *  - `Load(slot)` returns the stored value and `Assign(slot, value)` replaces it.
 *  - `Reset(slot)` marks a slot as never stated. `Forget(slot)` marks it as unknown.
 *  - `Constant(bits)` lifts a literal into the domain.
 *  - `Equal(a, b)` and `IsUnset(a)` return a Truth. They must return kUnknown unless the answer holds for every
 * concrete value that the arguments stand for.
 *  - `Less(a, b)`, `Maximum(a, b)` and `Subtract(a, b)` work on item counts. An unset slot counts as zero, and zero may
 *    be stored either way.
 *  - `Require(clause, slot, truth, expected)` records the verdict of one requirement on `slot`.
 *
 * An `Operation` names the slots of the execution unit it runs on: `Startup()`, `Seat()`, `Live()`, `Teardown()`,
 * `ForEachRecord(f)`, `ForEachSnapshot(f)` (snapshot slot, operand slot) and `Recorded(slot)`, which maps an operand
 * slot to its snapshot slot and a record slot to itself. `Id()` identifies the operation and `NeedsTeardown()` tells
 * whether it must be uninitialized before another one is seated.
 *
 * `Arguments::ForEach(f)` passes the slot and the value of each stated argument.
 *
 * The rules never branch on a domain value. Verdicts and next states therefore depend on the domain only through the
 * functions above, which is what the consistency argument between backends relies on.
 */
template <class Machine, class Arguments>
constexpr void Configure(Machine& machine, const Arguments& arguments) {
    arguments.ForEach([&](const auto slot, const auto value) { machine.Assign(slot, value); });
}

/** Records that the kernel has programmed the execution unit from scratch. */
template <class Machine, class Unit>
constexpr void Start(Machine& machine, const Unit& unit) {
    machine.Assign(unit.Startup(), machine.Constant(1));
}

/** Seats `operation`, forgets what the previous one recorded and takes a snapshot of the stated operands. */
template <class Machine, class Operation, class Arguments>
constexpr void Init(Machine& machine, const Operation& operation, const Arguments& arguments) {
    const auto pending{machine.Load(operation.Teardown())};
    const auto id{machine.Constant(operation.Id())};
    machine.Require(
        Clause::kTeardown, operation.Teardown(), Or(machine.IsUnset(pending), machine.Equal(pending, id)), id);

    operation.ForEachRecord([&](const auto record) { machine.Reset(record); });
    operation.ForEachSnapshot([&](const auto snapshot, const auto) { machine.Reset(snapshot); });
    machine.Assign(operation.Seat(), id);
    machine.Assign(operation.Live(), machine.Constant(static_cast<std::uint32_t>(Status::kInitialized)));
    if (operation.NeedsTeardown()) {
        machine.Assign(operation.Teardown(), id);
    } else {
        machine.Reset(operation.Teardown());
    }
    arguments.ForEach([&](const auto slot, const auto value) { machine.Assign(operation.Recorded(slot), value); });
}

/** Requirements shared by every use of a seated operation. */
template <class Machine, class Operation, class Arguments>
constexpr void RequireSeated(Machine& machine, const Operation& operation, const Arguments& arguments) {
    const auto id{machine.Constant(operation.Id())};
    const auto dead{machine.Constant(static_cast<std::uint32_t>(Status::kUninitialized))};
    machine.Require(Clause::kSeat, operation.Seat(), machine.Equal(machine.Load(operation.Seat()), id), id);
    machine.Require(Clause::kLive, operation.Live(), Not(machine.Equal(machine.Load(operation.Live()), dead)), dead);
    arguments.ForEach([&](const auto slot, const auto value) {
        machine.Require(Clause::kField, slot, machine.Equal(machine.Load(slot), value), value);
    });
    operation.ForEachSnapshot([&](const auto snapshot, const auto operand) {
        const auto recorded{machine.Load(snapshot)};
        machine.Require(
            Clause::kSnapshot,
            operand,
            Or(machine.IsUnset(recorded), machine.Equal(machine.Load(operand), recorded)),
            recorded);
    });
}

template <class Machine, class Operation, class Arguments>
constexpr void Execute(Machine& machine, const Operation& operation, const Arguments& arguments) {
    const auto started{machine.Load(operation.Startup())};
    machine.Require(Clause::kStartup, operation.Startup(), Not(machine.IsUnset(started)), machine.Constant(1));
    RequireSeated(machine, operation, arguments);
    machine.Assign(operation.Live(), machine.Constant(static_cast<std::uint32_t>(Status::kExecuted)));
}

template <class Machine, class Operation, class Arguments>
constexpr void Uninit(Machine& machine, const Operation& operation, const Arguments& arguments) {
    RequireSeated(machine, operation, arguments);
    machine.Assign(operation.Live(), machine.Constant(static_cast<std::uint32_t>(Status::kUninitialized)));
    machine.Reset(operation.Teardown());
}

/** Obligations at the end of a kernel. The operations in `may_stay_open` need no teardown there. */
template <class Machine, class Unit, class Operations>
constexpr void Exit(Machine& machine, const Unit& unit, const Operations& may_stay_open) {
    const auto pending{machine.Load(unit.Teardown())};
    auto holds{machine.IsUnset(pending)};
    for (const auto operation : may_stay_open) {
        holds = Or(holds, machine.Equal(pending, machine.Constant(operation)));
    }
    machine.Require(Clause::kTeardown, unit.Teardown(), holds, pending);
}

/**
 * Rules for a window: a number of items that a thread may use until it gives them back.
 *
 * The same four rules describe tiles of a circular buffer and an acquired section of the destination register.
 * `Open` grants `count` items. It does not add to a window that is already larger, like repeated waits for tiles.
 */
template <class Machine, class Slot, class Value>
constexpr void Open(Machine& machine, const Slot slot, const Value count) {
    machine.Assign(slot, machine.Maximum(machine.Load(slot), count));
}

/** Uses item `index`, which must lie inside the open window. */
template <class Machine, class Slot, class Value>
constexpr void Use(Machine& machine, const Slot slot, const Value index) {
    machine.Require(Clause::kWindow, slot, machine.Less(index, machine.Load(slot)), index);
}

/** Uses the first `count` items, all of which must lie inside the open window. */
template <class Machine, class Slot, class Value>
constexpr void Cover(Machine& machine, const Slot slot, const Value count) {
    machine.Require(Clause::kWindow, slot, Not(machine.Less(machine.Load(slot), count)), count);
}

/** Gives `count` items back. More items than the window holds violate the contract. */
template <class Machine, class Slot, class Value>
constexpr void Close(Machine& machine, const Slot slot, const Value count) {
    const auto held{machine.Load(slot)};
    machine.Require(Clause::kBalance, slot, Not(machine.Less(held, count)), count);
    machine.Assign(slot, machine.Subtract(held, count));
}

/** Replaces the window by one of `count` items. */
template <class Machine, class Slot, class Value>
constexpr void Set(Machine& machine, const Slot slot, const Value count) {
    machine.Assign(slot, count);
}

/** Gives the whole window back. There must be one. */
template <class Machine, class Slot>
constexpr void Drop(Machine& machine, const Slot slot) {
    const auto held{machine.Load(slot)};
    machine.Require(Clause::kBalance, slot, machine.Less(machine.Constant(0), held), machine.Constant(1));
    machine.Reset(slot);
}

/** Requires at the end of a kernel that the window was given back. */
template <class Machine, class Slot>
constexpr void RequireClosed(Machine& machine, const Slot slot) {
    machine.Require(
        Clause::kBalance, slot, Not(machine.Less(machine.Constant(0), machine.Load(slot))), machine.Constant(0));
}

}  // namespace tt::lint::contract
