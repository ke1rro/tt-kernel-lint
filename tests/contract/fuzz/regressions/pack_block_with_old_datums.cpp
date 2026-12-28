#include "api/compute/common.h"
#include "api/compute/pack.h"
#include "api/compute/reduce.h"
#include "api/compute/tile_move_copy.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    cb_reserve_back(16, 2);
    copy_init(0);
    tile_regs_acquire();
    copy_tile(0, 0, 0);
    copy_tile(0, 0, 1);
    reduce_init<PoolType::SUM, ReduceDim::REDUCE_COL>(0, 1, 16);
    reduce_tile<PoolType::SUM, ReduceDim::REDUCE_COL>(0, 1, 0, 0, 1);
    reduce_uninit();
    tile_regs_commit();
    tile_regs_wait();
    pack_block(0, 16, 2);
    tile_regs_release();
    cb_push_back(16, 2);
}
