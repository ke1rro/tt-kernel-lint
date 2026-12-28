#include "api/compute/common.h"
#include "api/compute/tile_move_copy.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 16);
    MATH((ckernel::cfg_reg_rmw_tensix<ALU_ACC_CTRL_Fp32_enabled_RMW>(!DST_ACCUM_MODE)));
    copy_init(0);
    cb_wait_front(0, 1);
    tile_regs_acquire();
    copy_tile(0, 0, 0);
    tile_regs_commit();
    cb_pop_front(0, 1);
}
