#pragma once

#include "sanitizer/settings.h"

#if defined(LLK_SAN_ENABLE)

#include <new>
#include <utility>

#include "ttc/monitor.hpp"

namespace llk::san {

extern State* const state;

namespace detail {

constexpr Thread get_thread() { return static_cast<Thread>(COMPILE_FOR_TRISC); }

[[gnu::always_inline]] inline ttc::monitor::Region& Region() {
    static_assert(sizeof(ttc::monitor::Region) <= 1024, "the monitor must fit in the MEM_LLK_DEBUG region");
    return *reinterpret_cast<ttc::monitor::Region*>(state);
}

template <ttc::EventKind K, Thread T, class Rule>
[[gnu::always_inline]] inline void Apply(const Rule& rule) {
    ttc::monitor::Machine<K, static_cast<std::uint32_t>(T)> machine{Region()};
    rule(machine);
    machine.Finish();
}

template <class... Vs>
[[gnu::always_inline]] constexpr auto Pack(const Vs&... values) {
    return ttc::monitor::Arguments{[&](const auto& f) { (ttc::monitor::VisitArgument(values, f), ...); }};
}

}  // namespace detail

template <Thread T = detail::get_thread()>
SAN_FUNC inline void thread_init() {
    auto& region{detail::Region()};
    region.silent[static_cast<std::uint32_t>(T)] = 0;
    region.logs[static_cast<std::uint32_t>(T)] = {};
    region.sections[static_cast<std::uint32_t>(T)] = 0;
    if constexpr (T == Thread::TRISC0) {
        for (auto& held : region.readable) {
            held = 0;
        }
    } else if constexpr (T == Thread::TRISC2) {
        for (auto& held : region.writable) {
            held = 0;
        }
    } else {
        region.covered = 0;
        for (auto& owner : region.registers) {
            owner = 0;
        }
    }
    detail::exu_dispatch([&](const auto unit) {
        if constexpr (detail::is_exu_native(unit.value, T)) {
            ttc::monitor::Unit<unit.value>(region) = {};
        }
    });
}

template <Thread T = detail::get_thread(), class... Vs>
SAN_FUNC inline void configure(const Vs&... values) {
    detail::Apply<ttc::EventKind::kConfigure, T>(
        [&](auto& machine) { ttc::Configure(machine, detail::Pack(values...)); });
}

template <Thread T = detail::get_thread(), class... Vs>
SAN_FUNC inline void reconfigure(const Vs&... values) {
    detail::Apply<ttc::EventKind::kReconfigure, T>(
        [&](auto& machine) { ttc::Configure(machine, detail::Pack(values...)); });
}

template <class Op, Thread T = detail::get_thread(), class... Vs>
SAN_FUNC inline void init(const Vs&... values) {
    detail::Apply<ttc::EventKind::kInit, T>(
        [&](auto& machine) { ttc::Init(machine, ttc::monitor::OperationView<Op>{}, detail::Pack(values...)); });
}

template <class Op, Thread T = detail::get_thread(), class... Vs>
SAN_FUNC inline void execute(const Vs&... values) {
    detail::Apply<ttc::EventKind::kExecute, T>(
        [&](auto& machine) { ttc::Execute(machine, ttc::monitor::OperationView<Op>{}, detail::Pack(values...)); });
}

template <class Op, Thread T = detail::get_thread(), class... Vs>
SAN_FUNC inline void uninit(const Vs&... values) {
    detail::Apply<ttc::EventKind::kUninit, T>(
        [&](auto& machine) { ttc::Uninit(machine, ttc::monitor::OperationView<Op>{}, detail::Pack(values...)); });
}

namespace detail {

template <Thread T = get_thread()>
SAN_FUNC inline void ForgetUnits() {
    Apply<ttc::EventKind::kUnsupported, T>([&](auto& machine) {
        exu_dispatch([&](const auto unit) {
            if constexpr (is_exu_native(unit.value, T)) {
                ttc::Havoc(machine, ttc::monitor::UnitView<unit.value>{});
            }
        });
    });
}

}  // namespace detail

template <Thread T = detail::get_thread()>
SAN_FUNC inline void unsupported() {
    if constexpr (T == Thread::TRISC1) {
        if (detail::Region().covered != 0) {
            return;
        }
        for (auto& owner : detail::Region().registers) {
            owner = ttc::monitor::kUnknownOwner;
        }
    }
    detail::ForgetUnits<T>();
}

template <class Window, Thread T = detail::get_thread()>
SAN_FUNC inline void window_open(const std::uint32_t index, const std::uint32_t count) {
    detail::Apply<ttc::EventKind::kWindow, T>(
        [&](auto& machine) { ttc::Open(machine, ttc::monitor::WindowSlot<Window>{index}, machine.Constant(count)); });
}

template <class Window, Thread T = detail::get_thread()>
SAN_FUNC inline void window_use(const std::uint32_t index, const std::uint32_t item) {
    detail::Apply<ttc::EventKind::kWindow, T>(
        [&](auto& machine) { ttc::Use(machine, ttc::monitor::WindowSlot<Window>{index}, machine.Constant(item)); });
}

template <class Window, Thread T = detail::get_thread()>
SAN_FUNC inline void window_cover(const std::uint32_t index, const std::uint32_t count) {
    detail::Apply<ttc::EventKind::kWindow, T>(
        [&](auto& machine) { ttc::Cover(machine, ttc::monitor::WindowSlot<Window>{index}, machine.Constant(count)); });
}

template <class Window, Thread T = detail::get_thread()>
SAN_FUNC inline void window_close(const std::uint32_t index, const std::uint32_t count) {
    detail::Apply<ttc::EventKind::kWindow, T>(
        [&](auto& machine) { ttc::Close(machine, ttc::monitor::WindowSlot<Window>{index}, machine.Constant(count)); });
}

template <class Window, Thread T = detail::get_thread()>
SAN_FUNC inline void window_drop(const std::uint32_t index) {
    detail::Apply<ttc::EventKind::kWindow, T>(
        [&](auto& machine) { ttc::Drop(machine, ttc::monitor::WindowSlot<Window>{index}); });
}

/** Checks the obligations that must hold when the kernel returns. */
template <Thread T = detail::get_thread()>
SAN_FUNC inline void thread_exit() {
    detail::Apply<ttc::EventKind::kExit, T>([&](auto& machine) {
        ttc::RequireClosed(machine, ttc::monitor::WindowSlot<ttc::DestSection>{0});
        detail::exu_dispatch([&](const auto unit) {
            if constexpr (detail::is_exu_native(unit.value, T)) {
                ttc::Exit(machine, ttc::monitor::UnitView<unit.value>{});
            }
        });
    });
    auto& region{detail::Region()};
    auto& mailbox{region.mailbox[static_cast<std::uint32_t>(T)]};
    const auto& log{region.logs[static_cast<std::uint32_t>(T)]};
    mailbox = ttc::monitor::kEndOfKernel;
    mailbox = log.events;
    mailbox = log.undecided;
    mailbox = log.count;
}

template <Thread T = detail::get_thread()>
class SilentZone {
public:
    SilentZone() { ++detail::Region().silent[static_cast<std::uint32_t>(T)]; }
    ~SilentZone() { --detail::Region().silent[static_cast<std::uint32_t>(T)]; }
};

template <Thread T = detail::get_thread()>
class FunctionZone {};

namespace detail {

template <std::uint32_t Mask, class Rule>
[[gnu::always_inline]] inline void ApplyToRegisters(const Rule& rule) {
    if constexpr (Mask != 0 && get_thread() == Thread::TRISC1) {
        if (Region().covered == 0) {
            Apply<ttc::EventKind::kRegisters, Thread::TRISC1>([&](auto& machine) {
                [&]<std::size_t... I>(std::index_sequence<I...>) {
                    ((((Mask >> I) & 1U) != 0 ? rule(machine, ttc::monitor::RegisterSlot{I}) : void()), ...);
                }(std::make_index_sequence<ttc::kSharedRegisters>{});
            });
        }
    }
}

}  // namespace detail

/** States that the enclosing code relies on the shared registers in `Mask`, which `Owner` must have loaded. */
template <std::uint32_t Owner, std::uint32_t Mask>
SAN_FUNC inline void registers_use() {
    detail::ApplyToRegisters<Mask>(
        [](auto& machine, const auto slot) { ttc::RequireOwner(machine, slot, machine.Constant(Owner)); });
}

/** States that the enclosing code loads the shared registers in `Mask` for `Owner`. */
template <std::uint32_t Owner, std::uint32_t Mask>
SAN_FUNC inline void registers_load() {
    detail::ApplyToRegisters<Mask>(
        [](auto& machine, const auto slot) { ttc::Claim(machine, slot, machine.Constant(Owner)); });
}

/** Contract of the enclosing function. It relies on `Uses` when it is entered and has loaded `Loads` when it returns.
 */
template <std::uint32_t Owner, std::uint32_t Uses, std::uint32_t Loads, ttc::CalleeHooks Hooks>
class Contract {
public:
    SAN_FUNC Contract() {
        registers_use<Owner, Uses>();
        if constexpr (Hooks == ttc::CalleeHooks::kForgetUnits) {
            if (detail::Region().covered == 0) {
                detail::ForgetUnits();
            }
        }
        if constexpr (Hooks != ttc::CalleeHooks::kApply) {
            ++detail::Region().covered;
        }
    }
    SAN_FUNC ~Contract() {
        if constexpr (Hooks != ttc::CalleeHooks::kApply) {
            --detail::Region().covered;
        }
        registers_load<Owner, Loads>();
    }
};

}  // namespace llk::san

#define LLK_CONTRACT(...) [[maybe_unused]] const llk::san::Contract<__VA_ARGS__> _contract_
#define LLK_SAN_FUNCTION() ((void)0)
#define LLK_SAN_SILENT_ZONE() [[maybe_unused]] llk::san::SilentZone<> _silent_zone_
#define SAN_HOOK(...)             \
    do {                          \
        using namespace llk::san; \
        using llk::san::Operand;  \
        __VA_ARGS__;              \
    } while (false)

#else

#define LLK_CONTRACT(...) ((void)0)
#define LLK_SAN_FUNCTION() ((void)0)
#define LLK_SAN_SILENT_ZONE() ((void)0)
#define SAN_HOOK(...) ((void)0)

#endif
