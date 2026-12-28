#include "api/compute/common.h"
#include "api/compute/reconfig_data_format.h"
#include "api/compute/reduce.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    reduce_init<PoolType::SUM, ReduceDim::REDUCE_COL>(0, 1, 16);
    reconfig_data_format_srcb(2);
    reconfig_data_format_srcb_skip_int8(1);
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    tile_regs_acquire();
    UNPACK((llk_unpack_AB_reduce<PoolType::SUM, ReduceDim::REDUCE_COL>(0, 1, 0, 0)));
    reduce_tile_math<PoolType::SUM, ReduceDim::REDUCE_COL>(0);
    tile_regs_commit();
    cb_pop_front(0, 1);
    cb_pop_front(1, 1);
}
