#include "api/compute/common.h"
#include "api/compute/reduce.h"
#include "api/compute/tile_move_copy.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    cb_wait_front(0, 1);
    reduce_init<PoolType::SUM, ReduceDim::REDUCE_ROW>(0, 1, 16);
    copy_init(0);
    reduce_uninit();
    tile_regs_acquire();
    copy_tile(0, 0, 0);
    tile_regs_commit();
}
