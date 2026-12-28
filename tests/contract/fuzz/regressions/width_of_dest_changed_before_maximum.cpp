#include "api/compute/common.h"
#include "api/compute/reduce.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    MATH((ckernel::cfg_reg_rmw_tensix<ALU_ACC_CTRL_Fp32_enabled_RMW>(!DST_ACCUM_MODE)));
    reduce_init<PoolType::MAX, ReduceDim::REDUCE_COL>(0, 1, 16);
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    tile_regs_acquire();
    reduce_tile<PoolType::MAX, ReduceDim::REDUCE_COL>(0, 1, 0, 0, 0);
    tile_regs_commit();
    cb_pop_front(0, 1);
    cb_pop_front(1, 1);
}
