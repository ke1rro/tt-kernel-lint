#include "sanitizer/api.h"

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <random>
#include <string>
#include <utility>

namespace llk::san {
constexpr std::size_t kRegionBytes{1024};
alignas(32) static std::byte storage[kRegionBytes]{};
static_assert(sizeof(State) <= kRegionBytes);
State* const state{new (storage) State{}};
}  // namespace llk::san

namespace {

using namespace llk::san;
using llk::san::Operand;

constexpr std::uint32_t kValues{2};
std::mt19937 generator;

#if defined(TTC_MONITOR)
void PrintVerdict() {
    const auto& logs{detail::Region().logs};
    for (std::uint32_t thread{0}; thread < 3; ++thread) {
        if (logs[thread].count > 0) {
            std::printf(" llk::san clause=%u", (logs[thread].entries[0].tag >> 16) & 0xffU);
        }
        detail::Region().logs[thread] = {};
    }
}
#else
void PrintVerdict() {}
#endif

std::uint32_t Pick(const std::uint32_t bound) {
    return std::uniform_int_distribution<std::uint32_t>{0, bound - 1}(generator);
}

void Note(const char* const kind, const std::uint32_t operation) { std::printf("%s %u", kind, operation); }

template <class F>
auto Argument() {
    const std::uint32_t value{Pick(kValues)};
    std::printf(" %u", value);
    return StateVal<F>(static_cast<typename F::Type>(value));
}

template <class... Fs>
struct Fields {};

template <class Op, Thread T, class... Gs, class... Fs>
void Step(Fields<Gs...>, Fields<Fs...>, const std::uint32_t id) {
    switch (Pick(8)) {
        case 0:
            Note("init", id);
            init<Op, T>(Argument<Gs>()..., Argument<Fs>()...);
            break;
        case 1:
            Note("init-operation-only", id);
            init<Op, T>(Argument<Gs>()...);
            break;
        case 2:
            Note("init-bare", id);
            init<Op, T>();
            break;
        case 3:
            Note("execute", id);
            execute<Op, T>(Argument<Gs>()..., Argument<Fs>()...);
            break;
        case 4:
            Note("execute-operation-only", id);
            execute<Op, T>(Argument<Gs>()...);
            break;
        case 5:
            Note("execute-bare", id);
            execute<Op, T>();
            break;
        case 6:
            Note("uninit", id);
            uninit<Op, T>();
            break;
        default:
            Note("reconfigure", id);
            reconfigure<T>(Argument<Fs>()...);
            break;
    }
}

using Unpack = Operand<Exu::Unpack>;
using Packer = Operand<Exu::Pack>;
using Datacopy = OperationFpuEltwiseUnaryDatacopy;

#if defined(TTC_EXTENDED)
constexpr std::uint32_t kExtendedSteps{3};

template <class Window, Thread T>
void WindowStep(const std::uint32_t id) {
    constexpr std::uint32_t kInstances{2};
    constexpr std::uint32_t kLargestCount{4};
    const std::uint32_t instance{Pick(kInstances)};
    const std::uint32_t amount{Pick(kLargestCount)};
    const std::uint32_t action{Pick(5)};
    constexpr const char* kNames[]{"open", "use", "close", "drop", "cover"};
    std::printf("%s %u %u %u", kNames[action], id, instance, amount);
    switch (action) {
        case 0: window_open<Window, T>(instance, amount); break;
        case 1: window_use<Window, T>(instance, amount); break;
        case 2: window_close<Window, T>(instance, amount); break;
        case 3: window_drop<Window, T>(instance); break;
        default: window_cover<Window, T>(instance, amount); break;
    }
}

void ExtendedStep(const std::uint32_t choice) {
    if (choice == 0) {
        WindowStep<ttc::ReadableTiles, Thread::TRISC0>(1);
    } else if (choice == 1) {
        WindowStep<ttc::WritableTiles, Thread::TRISC2>(2);
    } else if (Pick(4) == 0) {
        Note("unsupported", 1);
        unsupported<Thread::TRISC1>();
    } else {
        Note("exit", 1);
        thread_exit<Thread::TRISC1>();
    }
}
#else
constexpr std::uint32_t kExtendedSteps{0};
void ExtendedStep(std::uint32_t) {}
#endif

void RandomStep() {
    using A = Fields<Unpack::InputFormatA, Unpack::OutputFormatA>;
    using B = Fields<Unpack::InputFormatB, Unpack::FaceHeightB>;
    using P = Fields<Packer::OutputFormat, Packer::NumFaces>;
    using M = Fields<Operand<Exu::Fpu>::Format>;
    const std::uint32_t choice{Pick(8 + kExtendedSteps)};
    if (choice >= 8) {
        ExtendedStep(choice - 8);
        return;
    }
    switch (choice) {
        case 0:
            Step<OperationUnpackUnary, Thread::TRISC0>(Fields<OperationUnpackUnary::BroadcastType>{}, A{}, 0);
            break;
        case 1:
            Step<OperationUnpackBinary, Thread::TRISC0>(
                Fields<OperationUnpackBinary::BroadcastType, OperationUnpackBinary::Transpose>{}, B{}, 1);
            break;
        case 2: Step<OperationUnpackTilize, Thread::TRISC0>(Fields<OperationUnpackTilize::BlockCtDim>{}, A{}, 2); break;
        case 3: Step<Datacopy, Thread::TRISC1>(Fields<Datacopy::DataCopyType, Datacopy::NumFaces>{}, M{}, 3); break;
        case 4: Step<OperationFpuReduce, Thread::TRISC1>(Fields<OperationFpuReduce::PoolType>{}, M{}, 4); break;
        case 5: Step<OperationPack, Thread::TRISC2>(Fields<OperationPack::NumTiles>{}, P{}, 5); break;
        case 6: Step<OperationPackUntilize, Thread::TRISC2>(Fields<OperationPackUntilize::BlockCtDim>{}, P{}, 6); break;
        default:
            Note("configure", 0);
            configure<Thread::TRISC0>(Argument<Unpack::InputFormatA>());
            break;
    }
}

}  // namespace

int main(const int argc, const char* const* const argv) {
    const std::uint32_t first{argc > 1 ? static_cast<std::uint32_t>(std::atoi(argv[1])) : 0};
    const std::uint32_t last{argc > 2 ? static_cast<std::uint32_t>(std::atoi(argv[2])) : first + 1};
    const std::uint32_t steps{argc > 3 ? static_cast<std::uint32_t>(std::atoi(argv[3])) : 40};
    for (std::uint32_t seed{first}; seed < last; ++seed) {
        generator.seed(seed);
        thread_init<Thread::TRISC0>();
        thread_init<Thread::TRISC1>();
        thread_init<Thread::TRISC2>();
        for (std::uint32_t step{0}; step < steps; ++step) {
            std::printf("@%u.%u ", seed, step);
            RandomStep();
            PrintVerdict();
            std::printf("\n");
        }
    }
    return 0;
}
