#include <cstdint>

#include "api/compute/common.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "api/compute/eltwise_binary.h"
#include "api/compute/pack.h"
#include "sanitizer/api.h"

namespace {

#ifdef TRISC_MATH
void EnableIntegerMath() {
    SAN_HOOK(
        llk::san::reconfigure(
            llk::san::StateVal<llk::san::Operand<llk::san::Exu::Fpu>::Format>(
                static_cast<std::uint32_t>(DataFormat::Float16_b))));
    cfg_reg_rmw_tensix<ALU_ACC_CTRL_INT8_math_enabled_RMW>(1);
}
#endif

}  // namespace

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    add_init(0, 1);
    MATH((EnableIntegerMath()));
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    cb_reserve_back(16, 1);
    tile_regs_acquire();
    add_tiles(0, 1, 0, 0, 0);
    tile_regs_commit();
    tile_regs_wait();
    pack_tile(0, 16);
    tile_regs_release();
    cb_push_back(16, 1);
    cb_pop_front(0, 1);
    cb_pop_front(1, 1);
}
