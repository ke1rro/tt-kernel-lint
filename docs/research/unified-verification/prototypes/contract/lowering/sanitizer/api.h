#pragma once

#include "sanitizer/operation.h"
#include "sanitizer/types.h"
#include "ttc/windows.hpp"

namespace ttc::lowered {

struct Configure;
struct Reconfigure;
struct Init;
struct Execute;
struct Uninit;
struct Unsupported;
struct ThreadInit;
struct SilentPush;
struct SilentPop;
struct WindowOpen;
struct WindowUse;
struct WindowClose;
struct WindowCover;
struct WindowDrop;
struct RegistersUse;
struct RegistersLoad;
struct RegistersForget;
struct ContractPush;
struct ContractPop;

struct Discarded {
    using Type = int;
};

/** An argument that is a number instead of a field. */
struct Number {
    using Type = std::uint32_t;
};

template <std::uint32_t Id, bool MustClose>
struct Window;

template <class W>
using DescribeWindow = Window<W::kId, W::kMustClose>;

template <class Op, llk::san::Exu E, bool NeedsTeardown, class Record, class Operands>
struct Operation;

template <class... Operands>
struct Units;

/** Marks one hook in the generated IR. The mangled name carries the kind, the subject and the field of each argument.
 */
template <class Kind, class Subject, class... Fields>
void Event(typename Fields::Type...) noexcept;

template <class V>
struct Argument {
    using Field = Discarded;
    static constexpr int Get(const V&) { return 0; }
};

template <class F>
struct Argument<llk::san::StateVal<F>> {
    using Field = F;
    static constexpr typename F::Type Get(const llk::san::StateVal<F>& value) { return value.value; }
};

template <class Op>
using Describe = Operation<
    Op,
    Op::exu(),
    Op::hoistable() == llk::san::Hoistable::No,
    typename Op::Struct,
    typename llk::san::Operand<Op::exu()>::Struct>;

#if COMPILE_FOR_TRISC == 0
using NativeUnits = Units<llk::san::Operand<llk::san::Exu::Unpack>::Struct>;
#elif COMPILE_FOR_TRISC == 1
using NativeUnits =
    Units<llk::san::Operand<llk::san::Exu::Fpu>::Struct, llk::san::Operand<llk::san::Exu::Sfpu>::Struct>;
#else
using NativeUnits = Units<llk::san::Operand<llk::san::Exu::Pack>::Struct>;
#endif

}  // namespace ttc::lowered

namespace llk::san {

inline void thread_init() { ttc::lowered::Event<ttc::lowered::ThreadInit, ttc::lowered::NativeUnits>(); }

template <class... Vs>
inline void configure(const Vs&... values) {
    using namespace ttc::lowered;
    Event<ttc::lowered::Configure, void, typename Argument<Vs>::Field...>(Argument<Vs>::Get(values)...);
}

template <class... Vs>
inline void reconfigure(const Vs&... values) {
    using namespace ttc::lowered;
    Event<ttc::lowered::Reconfigure, void, typename Argument<Vs>::Field...>(Argument<Vs>::Get(values)...);
}

template <class Op, class... Vs>
inline void init(const Vs&... values) {
    using namespace ttc::lowered;
    Event<ttc::lowered::Init, Describe<Op>, typename Argument<Vs>::Field...>(Argument<Vs>::Get(values)...);
}

template <class Op, class... Vs>
inline void execute(const Vs&... values) {
    using namespace ttc::lowered;
    Event<ttc::lowered::Execute, Describe<Op>, typename Argument<Vs>::Field...>(Argument<Vs>::Get(values)...);
}

template <class Op, class... Vs>
inline void uninit(const Vs&... values) {
    using namespace ttc::lowered;
    Event<ttc::lowered::Uninit, Describe<Op>, typename Argument<Vs>::Field...>(Argument<Vs>::Get(values)...);
}

inline void unsupported() {
    ttc::lowered::Event<ttc::lowered::RegistersForget, void>();
    ttc::lowered::Event<ttc::lowered::Unsupported, ttc::lowered::NativeUnits>();
}

template <class W>
inline void window_open(const std::uint32_t index, const std::uint32_t count) {
    using namespace ttc::lowered;
    Event<WindowOpen, DescribeWindow<W>, Number, Number>(index, count);
}

template <class W>
inline void window_use(const std::uint32_t index, const std::uint32_t item) {
    using namespace ttc::lowered;
    Event<WindowUse, DescribeWindow<W>, Number, Number>(index, item);
}

template <class W>
inline void window_cover(const std::uint32_t index, const std::uint32_t count) {
    using namespace ttc::lowered;
    Event<WindowCover, DescribeWindow<W>, Number, Number>(index, count);
}

template <class W>
inline void window_close(const std::uint32_t index, const std::uint32_t count) {
    using namespace ttc::lowered;
    Event<WindowClose, DescribeWindow<W>, Number, Number>(index, count);
}

template <class W>
inline void window_drop(const std::uint32_t index) {
    using namespace ttc::lowered;
    Event<WindowDrop, DescribeWindow<W>, Number>(index);
}

inline void thread_exit() {}

class SilentZone {
public:
    SilentZone() { ttc::lowered::Event<ttc::lowered::SilentPush, void>(); }
    ~SilentZone() { ttc::lowered::Event<ttc::lowered::SilentPop, void>(); }
};

/** States that the enclosing code relies on the shared registers in `Mask`, which `Owner` must have loaded. */
template <std::uint32_t Owner, std::uint32_t Mask>
inline void registers_use() {
    using namespace ttc::lowered;
    Event<RegistersUse, void, Number, Number>(Mask, Owner);
}

/** States that the enclosing code loads the shared registers in `Mask` for `Owner`. */
template <std::uint32_t Owner, std::uint32_t Mask>
inline void registers_load() {
    using namespace ttc::lowered;
    Event<RegistersLoad, void, Number, Number>(Mask, Owner);
}

/** Contract of the enclosing function. It relies on `Uses` when it is entered and has loaded `Loads` when it returns.
 */
template <std::uint32_t Owner, std::uint32_t Uses, std::uint32_t Loads, ttc::CalleeHooks Hooks>
class Contract {
public:
    Contract() {
        registers_use<Owner, Uses>();
        if constexpr (Hooks == ttc::CalleeHooks::kForgetUnits) {
            ttc::lowered::Event<ttc::lowered::Unsupported, ttc::lowered::NativeUnits>();
        }
        if constexpr (Hooks != ttc::CalleeHooks::kApply) {
            ttc::lowered::Event<ttc::lowered::ContractPush, void>();
        }
    }
    ~Contract() {
        if constexpr (Hooks != ttc::CalleeHooks::kApply) {
            ttc::lowered::Event<ttc::lowered::ContractPop, void>();
        }
        registers_load<Owner, Loads>();
    }
};

}  // namespace llk::san

#define LLK_CONTRACT(...) [[maybe_unused]] const llk::san::Contract<__VA_ARGS__> _contract_
#define LLK_SAN_FUNCTION() ((void)0)
#define LLK_SAN_SILENT_ZONE() [[maybe_unused]] llk::san::SilentZone _silent_zone_
#define SAN_HOOK(...)             \
    do {                          \
        using namespace llk::san; \
        using llk::san::Operand;  \
        __VA_ARGS__;              \
    } while (false)
