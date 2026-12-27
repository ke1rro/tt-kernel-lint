#include "api/compute/common.h"
#include "api/compute/pack_untilize.h"
#include "api/compute/reduce.h"
#include "api/compute/tile_move_copy.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    pack_untilize_dest_init<1, 1>(16);
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    cb_reserve_back(16, 1);
    copy_init(0);
    tile_regs_acquire();
    copy_tile(0, 0, 0);
    reduce_init<PoolType::SUM, ReduceDim::REDUCE_COL>(0, 1, 16);
    reduce_tile<PoolType::SUM, ReduceDim::REDUCE_COL>(0, 1, 0, 0, 0);
    reduce_uninit();
    tile_regs_commit();
    tile_regs_wait();
    pack_untilize_dest<1, 1>(16);
    tile_regs_release();
    pack_untilize_uninit(16);
    cb_push_back(16, 1);
}
