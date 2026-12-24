#include "r_kernel.hpp"

using llk::san::OperationFpuMatmul;
using llk::san::OperationFpuReduce;
using llk::san::StateVal;

inline void forgetting_callee() { LLK_CONTRACT(1, 0, 0, CalleeHooks::kForgetUnits); }
inline void preserving_caller() {
    LLK_CONTRACT(1, 0, 0, CalleeHooks::kPreserveUnits);
    forgetting_callee();
}
KERNEL(nested_forget) {
    H(init<OperationFpuReduce>(StateVal<OperationFpuReduce::PoolType>(1)));
    preserving_caller();
    H(execute<OperationFpuReduce>(StateVal<OperationFpuReduce::PoolType>(1)));
}

inline void initializing_callee() {
    LLK_CONTRACT(1, 0, 0, CalleeHooks::kPreserveUnits);
    llk::san::init<OperationFpuMatmul>();
}
KERNEL(preserved_init) {
    H(init<OperationFpuReduce>(StateVal<OperationFpuReduce::PoolType>(1)));
    initializing_callee();
    H(execute<OperationFpuReduce>(StateVal<OperationFpuReduce::PoolType>(1)));
}

inline void undescribed_callee() {
    LLK_CONTRACT(1, 0, 0, CalleeHooks::kPreserveUnits);
    llk::san::unsupported();
}
KERNEL(covered_unsupported) {
    H(init<OperationFpuReduce>(StateVal<OperationFpuReduce::PoolType>(1)));
    undescribed_callee();
    H(execute<OperationFpuReduce>(StateVal<OperationFpuReduce::PoolType>(1)));
}

KERNEL(index_out_of_range) {
    H(window_open<ReadableTiles>(70, 4));
    H(window_use<WritableTiles>(6, 0));
}
KERNEL(runtime_index_out_of_range) {
    H(window_open<ReadableTiles>(64 + input[0] % 8, 4));
    H(window_use<WritableTiles>(input[0] % 8, 0));
}
KERNEL(second_section) {
    H(window_open<DestSection>(0, 8));
    H(window_use<DestSection>(1, 3));
    H(window_drop<DestSection>(1));
}

extern "C" const volatile std::uint32_t volatile_table[2];
const volatile std::uint32_t volatile_table[2]{4, 4};
KERNEL(volatile_table) {
    H(window_open<ReadableTiles>(0, volatile_table[input[0] & 1]));
    H(window_use<ReadableTiles>(0, 3));
}

KERNEL(last_iteration) {
    H(window_open<ReadableTiles>(0, 4));
#pragma clang loop unroll(disable)
    for (std::uint32_t i{0}; i < 4 + input[0] % 3; ++i) {
        H(window_use<ReadableTiles>(0, i));
    }
}
KERNEL(last_iteration_constant) {
    H(window_open<ReadableTiles>(0, 4));
#pragma clang loop unroll(disable)
    for (std::uint32_t i{0}; i < 5; ++i) {
        H(window_use<ReadableTiles>(0, i));
    }
}
KERNEL(last_iteration_symbolic) {
    const std::uint32_t count{input[0] % 5};
    H(window_open<ReadableTiles>(0, count));
#pragma clang loop unroll(disable)
    for (std::uint32_t i{0}; i < count; ++i) {
        H(window_use<ReadableTiles>(0, i + 1));
    }
}
KERNEL(last_iteration_stops_early) {
    H(window_open<ReadableTiles>(0, 4));
#pragma clang loop unroll(disable)
    for (std::uint32_t i{0}; i < 5; ++i) {
        H(window_use<ReadableTiles>(0, i));
        if (input[0] == 0) {
            break;
        }
    }
}
KERNEL(last_iteration_unreached) {
    H(window_open<ReadableTiles>(0, 4));
#pragma clang loop unroll(disable)
    for (std::uint32_t i{0}; i < 6; ++i) {
        if (next_value() == 0) {
            return;
        }
        H(window_use<ReadableTiles>(0, i));
    }
}
KERNEL(last_iteration_descending) {
    H(window_open<ReadableTiles>(0, 4));
#pragma clang loop unroll(disable)
    for (std::uint32_t i{8}; i-- > 0;) {
        H(window_use<ReadableTiles>(0, i));
    }
}

#if defined(LLK_SAN_ENABLE)
extern "C" {
extern const std::uint32_t input[16] __attribute__((alias("mutable_input")));
}
#endif
#include "r_main.hpp"
#if defined(LLK_SAN_ENABLE)
int main() {
    constexpr std::uint32_t kRuns{64};
    std::printf("{");
    Exercise("k_nested_forget", k_nested_forget, 256, 1);
    Exercise("k_preserved_init", k_preserved_init, 256, 1);
    Exercise("k_covered_unsupported", k_covered_unsupported, 256, 1);
    Exercise("k_index_out_of_range", k_index_out_of_range, 256, 1);
    Exercise("k_runtime_index_out_of_range", k_runtime_index_out_of_range, 256, kRuns);
    Exercise("k_second_section", k_second_section, 256, 1);
    Exercise("k_volatile_table", k_volatile_table, 256, kRuns);
    Exercise("k_last_iteration", k_last_iteration, 256, kRuns);
    Exercise("k_last_iteration_constant", k_last_iteration_constant, 256, 1);
    Exercise("k_last_iteration_symbolic", k_last_iteration_symbolic, 256, kRuns);
    Exercise("k_last_iteration_stops_early", k_last_iteration_stops_early, 1, 1);
    Exercise("k_last_iteration_unreached", k_last_iteration_unreached, 2, kRuns);
    Exercise("k_last_iteration_descending", k_last_iteration_descending, 256, kRuns, true);
    std::printf("}\n");
}
#endif
