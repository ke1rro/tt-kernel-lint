#include "api/compute/common.h"
#include "api/compute/eltwise_unary/negative.h"
#include "api/compute/tile_move_copy.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 16);
    copy_init(0);
    negative_tile_init();
    cb_wait_front(0, 1);
    tile_regs_acquire();
    copy_tile(0, 0, 0);
    MATH((ckernel::cfg_reg_rmw_tensix<ALU_ACC_CTRL_SFPU_Fp32_enabled_RMW>(!DST_ACCUM_MODE)));
    negative_tile(0);
    tile_regs_commit();
    cb_pop_front(0, 1);
}
