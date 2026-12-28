#include "api/compute/common.h"
#include "api/compute/pack.h"
#include "api/compute/reduce_custom.h"
#include "api/compute/experimental/sdpa_sub_custom.h"
// The masks of reduce_block_max_row are still set when the result of a subtraction is packed.
// reduce_block_max_row_uninit is missing.
void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    cb_reserve_back(16, 2);
    reduce_block_max_row_init<1>(16);
    tile_regs_acquire();
    reduce_block_max_row<1>(0, 1, 0, 0);
    tile_regs_commit();
    tile_regs_wait();
    pack_tile(0, 16);
    tile_regs_release();
    sub_bcast_cols_init_short_custom(0, 1, 1);
    tile_regs_acquire();
    sub_tiles_bcast_cols_custom(0, 1, 0, 0, 0, 1);
    tile_regs_commit();
    tile_regs_wait();
    pack_tile(0, 16);
    tile_regs_release();
    cb_push_back(16, 2);
    cb_pop_front(0, 1);
    cb_pop_front(1, 1);
}
