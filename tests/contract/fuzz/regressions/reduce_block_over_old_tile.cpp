#include "api/compute/common.h"
#include "api/compute/pack.h"
#include "api/compute/reduce_custom.h"
#include "api/compute/tile_move_copy.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    cb_wait_front(0, 2);
    cb_wait_front(1, 1);
    cb_reserve_back(16, 1);
    copy_init(0);
    tile_regs_acquire();
    copy_tile(0, 0, 0);
    reduce_block_max_row_init<2>(16);
    reduce_block_max_row<2>(0, 1, 0, 0);
    reduce_block_max_row_uninit(0);
    tile_regs_commit();
    tile_regs_wait();
    pack_tile(0, 16);
    tile_regs_release();
    cb_push_back(16, 1);
}
