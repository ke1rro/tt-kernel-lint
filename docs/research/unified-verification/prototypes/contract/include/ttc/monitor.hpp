#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

#include "sanitizer/operation.h"
#include "sanitizer/types.h"
#include "ttc/rules.hpp"
#include "ttc/windows.hpp"

namespace ttc {

/** The hook that produced a report. */
enum class EventKind : std::uint8_t {
    kConfigure = 1,
    kReconfigure,
    kInit,
    kExecute,
    kUninit,
    kUnsupported,
    kExit,
    kWindow,
    kRegisters
};

/** One violated requirement. `tag` packs the event kind, clause, execution unit and slot index, from the high byte
 * down. */
struct Report {
    std::uint32_t site;
    std::uint32_t tag;
    std::uint32_t expected;
    std::uint32_t actual;
};

/** Reports of one thread. `count` keeps counting after the entries are full. */
struct ReportLog {
    static constexpr std::size_t kCapacity{6};
    std::uint32_t events;
    std::uint32_t count;
    std::uint32_t undecided;
    Report entries[kCapacity];
};

/** Requirements that the monitor reports, one bit per Clause. Override it to match another policy. */
#if !defined(TTC_CLAUSE_MASK)
#define TTC_CLAUSE_MASK 0xffffffffU
#endif

namespace monitor {

using llk::san::Exu;

template <class Struct>
struct FieldCount;

template <class Group, class... Fields>
struct FieldCount<llk::san::detail::StateStructImpl<Group, llk::san::detail::FieldList<Fields...>, void>>
    : std::integral_constant<std::uint32_t, sizeof...(Fields)> {};

template <class List>
struct ListTraits;

template <class... Operations>
struct ListTraits<llk::san::OperationList<Operations...>> {
    static constexpr std::uint32_t MaxFields() {
        std::uint32_t maximum{0};
        ((maximum = FieldCount<typename Operations::Struct>::value > maximum
                        ? FieldCount<typename Operations::Struct>::value
                        : maximum),
         ...);
        return maximum;
    }
    template <class Operation>
    static constexpr std::uint32_t Id() {
        std::uint32_t id{0};
        std::uint32_t position{0};
        ((++position, id = std::is_same_v<Operation, Operations> ? position : id), ...);
        return id;
    }
};

template <Exu E>
struct Layout {
    using List = typename llk::san::ExuOperations<E>::type;
    static constexpr std::uint32_t kSeat{0};
    static constexpr std::uint32_t kLive{1};
    static constexpr std::uint32_t kTeardown{2};
    static constexpr std::uint32_t kOperand{3};
    static constexpr std::uint32_t kOperandCount{FieldCount<typename llk::san::Operand<E>::Struct>::value};
    static constexpr std::uint32_t kSnapshot{kOperand + kOperandCount};
    static constexpr std::uint32_t kRecord{kSnapshot + kOperandCount};
    static constexpr std::uint32_t kRecordCount{ListTraits<List>::MaxFields()};
    static constexpr std::uint32_t kSlots{kRecord + kRecordCount};
    static_assert(kSlots <= 32, "the presence masks hold 32 slots");
};

template <Exu E, std::uint32_t Index>
struct Slot {};

template <Exu E>
struct UnitState {
    std::uint32_t known;
    std::uint32_t unknown;
    std::uint32_t values[Layout<E>::kSlots];
};

template <class Window>
struct WindowSlot {
    std::uint32_t index;
};

/** Shared register of the MATH thread, see kSharedRegisters. */
struct RegisterSlot {
    std::uint32_t index;
};

inline constexpr std::uint32_t kUnknownOwner{0xffffffffU};

/** Tag that starts the record a thread posts when its kernel ends: events, undecided and count of its log follow. */
inline constexpr std::uint32_t kEndOfKernel{0xffffffffU};

/**
 * State of the three compute threads of one core.
 *
 * Window counts have 16 bits, like the tile counters of a circular buffer. A kernel must not open a larger window.
 * Window indices are taken modulo the number of instances, so that a wrong index cannot write outside the region.
 */
struct Region {
    /** One word per thread. Each report is posted here word by word, so that a tracer can follow a running kernel. */
    volatile std::uint32_t mailbox[4];
    std::uint32_t silent[3];
    std::uint32_t covered;
    std::uint32_t registers[kSharedRegisters];
    std::uint16_t sections[3];
    std::uint16_t readable[ReadableTiles::kInstances];
    std::uint16_t writable[WritableTiles::kInstances];
    UnitState<Exu::Unpack> unpack;
    UnitState<Exu::Fpu> fpu;
    UnitState<Exu::Sfpu> sfpu;
    UnitState<Exu::Pack> pack;
    ReportLog logs[3];
};

template <Exu E>
constexpr auto& Unit(Region& state) {
    if constexpr (E == Exu::Unpack) {
        return state.unpack;
    } else if constexpr (E == Exu::Fpu) {
        return state.fpu;
    } else if constexpr (E == Exu::Sfpu) {
        return state.sfpu;
    } else {
        return state.pack;
    }
}

template <class Window, std::uint32_t Thread>
constexpr std::uint16_t& Held(Region& state, const WindowSlot<Window> slot) {
    if constexpr (std::is_same_v<Window, DestSection>) {
        return state.sections[Thread];
    } else if constexpr (std::is_same_v<Window, ReadableTiles>) {
        return state.readable[slot.index % ReadableTiles::kInstances];
    } else {
        return state.writable[slot.index % WritableTiles::kInstances];
    }
}

struct Value {
    std::uint32_t bits;
    bool known;
    bool unknown;
};

[[gnu::noinline, gnu::cold]] inline void Write(
    ReportLog& log,
    volatile std::uint32_t& mailbox,
    const std::uint32_t tag,
    const std::uint32_t expected,
    const std::uint32_t actual) {
    const Report report{
        static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(__builtin_return_address(0))),
        tag,
        expected,
        actual};
    if (log.count < ReportLog::kCapacity) {
        log.entries[log.count] = report;
    }
    mailbox = report.tag;
    mailbox = report.site;
    mailbox = report.expected;
    mailbox = report.actual;
    ++log.count;
}

template <EventKind K, std::uint32_t Thread>
class Machine {
    Region& state_;
    bool reported_{false};
    bool undecided_{false};

public:
    explicit constexpr Machine(Region& state) : state_(state) {}

    template <Exu E, std::uint32_t I>
    [[gnu::always_inline]] constexpr Value Load(Slot<E, I>) const {
        const auto& unit{Unit<E>(state_)};
        return {unit.values[I], ((unit.known >> I) & 1U) != 0, ((unit.unknown >> I) & 1U) != 0};
    }
    template <Exu E, std::uint32_t I>
    [[gnu::always_inline]] constexpr void Assign(Slot<E, I>, const Value value) {
        auto& unit{Unit<E>(state_)};
        unit.values[I] = value.bits;
        unit.known |= 1U << I;
        unit.unknown &= ~(1U << I);
    }
    template <Exu E, std::uint32_t I>
    [[gnu::always_inline]] constexpr void Reset(Slot<E, I>) {
        auto& unit{Unit<E>(state_)};
        unit.known &= ~(1U << I);
        unit.unknown &= ~(1U << I);
    }
    template <Exu E, std::uint32_t I>
    [[gnu::always_inline]] constexpr void Forget(Slot<E, I>) {
        auto& unit{Unit<E>(state_)};
        unit.known &= ~(1U << I);
        unit.unknown |= 1U << I;
    }
    template <class Window>
    [[gnu::always_inline]] constexpr Value Load(const WindowSlot<Window> slot) const {
        const std::uint32_t held{Held<Window, Thread>(state_, slot)};
        return {held, held != 0, false};
    }
    template <class Window>
    [[gnu::always_inline]] constexpr void Assign(const WindowSlot<Window> slot, const Value value) {
        Held<Window, Thread>(state_, slot) = static_cast<std::uint16_t>(value.bits);
    }
    template <class Window>
    [[gnu::always_inline]] constexpr void Reset(const WindowSlot<Window> slot) {
        Held<Window, Thread>(state_, slot) = 0;
    }
    [[gnu::always_inline]] constexpr Value Load(const RegisterSlot slot) const {
        const std::uint32_t owner{state_.registers[slot.index]};
        return {owner, owner != 0 && owner != kUnknownOwner, owner == kUnknownOwner};
    }
    [[gnu::always_inline]] constexpr void Assign(const RegisterSlot slot, const Value value) {
        state_.registers[slot.index] = value.bits;
    }
    static constexpr Value Constant(const std::uint32_t bits) { return {bits, true, false}; }

    [[gnu::always_inline]] static constexpr Truth Less(const Value left, const Value right) {
        return left.bits < right.bits ? Truth::kTrue : Truth::kFalse;
    }
    [[gnu::always_inline]] static constexpr Value Maximum(const Value left, const Value right) {
        return left.bits < right.bits ? right : left;
    }
    [[gnu::always_inline]] static constexpr Value Subtract(const Value left, const Value right) {
        const std::uint32_t rest{left.bits < right.bits ? 0 : left.bits - right.bits};
        return {rest, rest != 0, false};
    }

    [[gnu::always_inline]] static constexpr Truth Equal(const Value left, const Value right) {
        if (left.unknown || right.unknown) {
            return Truth::kUnknown;
        }
        return left.known && right.known && left.bits == right.bits ? Truth::kTrue : Truth::kFalse;
    }
    [[gnu::always_inline]] static constexpr Truth IsUnset(const Value value) {
        return value.unknown ? Truth::kUnknown : (value.known ? Truth::kFalse : Truth::kTrue);
    }

    template <Exu E, std::uint32_t I>
    [[gnu::always_inline]] constexpr void Require(
        const Clause clause, const Slot<E, I> slot, const Truth truth, const Value expected) {
        if (truth == Truth::kTrue || reported_ || ((TTC_CLAUSE_MASK >> static_cast<std::uint32_t>(clause)) & 1U) == 0 ||
            state_.silent[Thread] != 0) {
            return;
        }
        if (truth == Truth::kUnknown) {
            undecided_ = true;
            return;
        }
        reported_ = true;
        constexpr std::uint32_t kPlace{
            (static_cast<std::uint32_t>(K) << 24) | (static_cast<std::uint32_t>(E) << 8) | I};
        Write(
            state_.logs[Thread],
            state_.mailbox[Thread],
            kPlace | (static_cast<std::uint32_t>(clause) << 16),
            expected.bits,
            Load(slot).bits);
    }

    template <class Window>
    [[gnu::always_inline]] constexpr void Require(
        const Clause clause, const WindowSlot<Window> slot, const Truth truth, const Value expected) {
        if (truth == Truth::kTrue || reported_ || ((TTC_CLAUSE_MASK >> static_cast<std::uint32_t>(clause)) & 1U) == 0 ||
            state_.silent[Thread] != 0) {
            return;
        }
        reported_ = true;
        constexpr std::uint32_t kPlace{(static_cast<std::uint32_t>(K) << 24) | ((4U + Window::kId) << 8)};
        Write(
            state_.logs[Thread],
            state_.mailbox[Thread],
            kPlace | (static_cast<std::uint32_t>(clause) << 16) | slot.index,
            expected.bits,
            Load(slot).bits);
    }

    [[gnu::always_inline]] constexpr void Require(
        const Clause clause, const RegisterSlot slot, const Truth truth, const Value expected) {
        if (truth == Truth::kTrue || reported_ || ((TTC_CLAUSE_MASK >> static_cast<std::uint32_t>(clause)) & 1U) == 0 ||
            state_.silent[Thread] != 0) {
            return;
        }
        if (truth == Truth::kUnknown) {
            undecided_ = true;
            return;
        }
        reported_ = true;
        constexpr std::uint32_t kPlace{(static_cast<std::uint32_t>(K) << 24) | (7U << 8)};
        Write(
            state_.logs[Thread],
            state_.mailbox[Thread],
            kPlace | (static_cast<std::uint32_t>(clause) << 16) | slot.index,
            expected.bits,
            Load(slot).bits);
    }

    constexpr void Finish() {
        ++state_.logs[Thread].events;
        if (undecided_ && !reported_) {
            ++state_.logs[Thread].undecided;
        }
    }
};

template <class F>
constexpr auto FieldSlot() {
    using Group = typename F::Group;
    if constexpr (llk::san::detail::is_operand_v<Group>) {
        constexpr Exu kUnit{llk::san::detail::operand_of<Group>::exu};
        return Slot<kUnit, Layout<kUnit>::kOperand + Group::Struct::template index<F>()>{};
    } else {
        constexpr Exu kUnit{Group::exu()};
        return Slot<kUnit, Layout<kUnit>::kRecord + Group::Struct::template index<F>()>{};
    }
}

template <std::uint32_t... I, class F>
constexpr void ForIndices(std::integer_sequence<std::uint32_t, I...>, const F& f) {
    (f(std::integral_constant<std::uint32_t, I>{}), ...);
}

template <Exu E>
struct UnitView {
    using L = Layout<E>;
    static constexpr auto Seat() { return Slot<E, L::kSeat>{}; }
    static constexpr auto Live() { return Slot<E, L::kLive>{}; }
    static constexpr auto Teardown() { return Slot<E, L::kTeardown>{}; }
    template <class F>
    static constexpr void ForEachRecord(const F& f) {
        ForIndices(std::make_integer_sequence<std::uint32_t, L::kRecordCount>{}, [&](const auto index) {
            f(Slot<E, L::kRecord + decltype(index)::value>{});
        });
    }
    template <class F>
    static constexpr void ForEachSnapshot(const F& f) {
        ForIndices(std::make_integer_sequence<std::uint32_t, L::kOperandCount>{}, [&](const auto index) {
            f(Slot<E, L::kSnapshot + decltype(index)::value>{}, Slot<E, L::kOperand + decltype(index)::value>{});
        });
    }
    template <class F>
    static constexpr void ForEachSlot(const F& f) {
        ForIndices(std::make_integer_sequence<std::uint32_t, L::kSlots>{}, [&](const auto index) {
            f(Slot<E, decltype(index)::value>{});
        });
    }
};

template <class Op>
struct OperationView : UnitView<Op::exu()> {
    static constexpr Exu kUnit{Op::exu()};
    static constexpr std::uint32_t Id() { return ListTraits<typename Layout<kUnit>::List>::template Id<Op>(); }
    static constexpr bool NeedsTeardown() { return Op::hoistable() == llk::san::Hoistable::No; }
    template <Exu E, std::uint32_t I>
    static constexpr auto Recorded(Slot<E, I>) {
        using L = Layout<kUnit>;
        static_assert(E == kUnit, "an operation only states operands of its own unit");
        if constexpr (I >= L::kOperand && I < L::kSnapshot) {
            return Slot<E, I + L::kOperandCount>{};
        } else {
            return Slot<E, I>{};
        }
    }
};

template <class Visit>
struct Arguments {
    Visit visit;
    template <class F>
    constexpr void ForEach(const F& f) const {
        visit(f);
    }
};

template <class Visit>
Arguments(Visit) -> Arguments<Visit>;

template <class F, class G>
constexpr void VisitArgument(const llk::san::StateVal<F>& value, const G& g) {
    g(FieldSlot<F>(), Value{static_cast<std::uint32_t>(value.value), true, false});
}
template <class T, class G>
constexpr void VisitArgument(const llk::san::StateDiscard<T>&, const G&) {}

}  // namespace monitor
}  // namespace ttc
