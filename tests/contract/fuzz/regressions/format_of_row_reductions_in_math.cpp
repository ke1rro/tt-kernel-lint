#include "api/compute/common.h"
#include "api/compute/reconfig_data_format.h"
#include "api/compute/reduce.h"

void kernel_main() {
    compute_kernel_hw_startup(1, 0, 16);
    reduce_init<PoolType::SUM, ReduceDim::REDUCE_ROW>(0, 1, 16);
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    tile_regs_acquire();
    reduce_tile<PoolType::SUM, ReduceDim::REDUCE_ROW>(0, 1, 0, 0, 0);
    reduce_uninit();
    reconfig_data_format(0, 1);
    reduce_init<PoolType::MAX, ReduceDim::REDUCE_ROW>(0, 1, 16);
    reduce_tile<PoolType::MAX, ReduceDim::REDUCE_ROW>(0, 1, 0, 0, 1);
    tile_regs_commit();
    cb_pop_front(0, 1);
    cb_pop_front(1, 1);
}
