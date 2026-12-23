#include <cstdint>

#include "api/dataflow/dataflow_api.h"

void kernel_main() {
    constexpr uint32_t kOutput{16};
    constexpr uint32_t kSettleCycles{20000};
    const uint32_t expected{get_arg_val<uint32_t>(0)};
    const uint32_t capacity{get_arg_val<uint32_t>(1)};
    volatile tt_l1_ptr uint32_t* const result{reinterpret_cast<volatile tt_l1_ptr uint32_t*>(get_arg_val<uint32_t>(2))};
    volatile tt_reg_ptr uint32_t* const clock{
        reinterpret_cast<volatile tt_reg_ptr uint32_t*>(RISCV_DEBUG_REG_WALL_CLOCK_L)};
    cb_wait_front(kOutput, expected);
    const uint32_t start{*clock};
    while (*clock - start < kSettleCycles) {
    }
    uint32_t received{expected};
    while (received < 2 * capacity && cb_pages_available_at_front(kOutput, received + 1)) {
        ++received;
    }
    *result = received;
}
