#include "api/compute/common.h"
#include "api/compute/bcast.h"
#include "api/compute/reduce.h"
#include "api/compute/pack.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    sub_bcast_rows_init(0, 1);
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    tile_regs_acquire();
    sub_tiles_bcast_rows(0, 1, 0, 0, 0);
    tile_regs_commit();
    reduce_init<PoolType::MAX, ReduceDim::REDUCE_COL>(0, 1, 16);
    tile_regs_wait();
    cb_reserve_back(16, 1);
    pack_tile(0, 16);
    cb_push_back(16, 1);
    tile_regs_release();
}
