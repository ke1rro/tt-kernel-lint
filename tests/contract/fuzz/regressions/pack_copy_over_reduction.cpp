#include "api/compute/common.h"
#include "api/compute/bcast.h"
#include "api/compute/reduce.h"
#include "api/compute/pack.h"
#include "api/compute/copy_dest_values.h"
#include "api/compute/eltwise_unary/fill.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    cb_reserve_back(16, 1);
    reduce_init<PoolType::SUM, ReduceDim::REDUCE_SCALAR>(0, 1, 16);
    tile_regs_acquire();
    reduce_tile<PoolType::SUM, ReduceDim::REDUCE_SCALAR>(0, 1, 0, 0, 0);
    fill_tile_init();
    fill_tile(1, 2.0f);
    copy_dest_values_init();
    copy_dest_values(1, 0);
    tile_regs_commit();
    tile_regs_wait();
    pack_tile(0, 16);
    tile_regs_release();
    cb_push_back(16, 1);
}
