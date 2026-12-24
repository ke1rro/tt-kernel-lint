#include "api/compute/common.h"
#include "api/compute/compute_kernel_api.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "api/compute/pack.h"
#include "api/compute/tile_move_copy.h"
#include "api/compute/reduce.h"
#include "api/compute/reduce_custom.h"
void Pack() {
    tile_regs_commit();
    tile_regs_wait();
    cb_reserve_back(16, 1);
    pack_tile(0, 16);
    cb_push_back(16, 1);
    tile_regs_release();
}
void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    reduce_block_max_row_init<1>(16);
    copy_init(0);
    tile_regs_acquire();
    copy_tile(0, 0, 0);
    Pack();
    tile_regs_acquire();
    reduce_block_max_row<1>(0, 1, 0, 0);
    Pack();
    reduce_block_max_row_uninit(0);
    cb_pop_front(0, 1);
    cb_pop_front(1, 1);
}
