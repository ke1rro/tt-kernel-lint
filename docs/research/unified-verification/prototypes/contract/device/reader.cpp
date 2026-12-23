#include <cstdint>

#include "api/dataflow/dataflow_api.h"

namespace {

void Wait(const uint32_t cycles) {
    volatile tt_reg_ptr uint32_t* const clock{
        reinterpret_cast<volatile tt_reg_ptr uint32_t*>(RISCV_DEBUG_REG_WALL_CLOCK_L)};
    const uint32_t start{*clock};
    while (*clock - start < cycles) {
    }
}

void Push(const uint32_t buffer, const uint16_t value) {
    cb_reserve_back(buffer, 1);
    const uint32_t address{get_write_ptr(buffer)};
    volatile tt_l1_ptr uint16_t* const tile{reinterpret_cast<volatile tt_l1_ptr uint16_t*>(address)};
    const uint32_t count{get_tile_size(buffer) / sizeof(uint16_t)};
    for (uint32_t i{0}; i < count; ++i) {
        tile[i] = value;
    }
    cb_push_back(buffer, 1);
}

}  // namespace

void kernel_main() {
    const uint32_t tiles{get_arg_val<uint32_t>(0)};
    const uint32_t delay{get_arg_val<uint32_t>(1)};
    const uint32_t left{get_arg_val<uint32_t>(2)};
    const uint32_t right{get_arg_val<uint32_t>(3)};
    for (uint32_t tile{0}; tile < tiles; ++tile) {
        Wait(delay);
        Push(0, static_cast<uint16_t>(left + tile * 0x80));
        Wait(delay);
        Push(1, static_cast<uint16_t>(right + tile * 0x80));
    }
}
