#include "api/compute/common.h"
#include "api/compute/mask.h"
#include "api/compute/pack.h"
#include "api/compute/tile_move_copy.h"
// mask_tile reads the mask from the Dst tile after the data, here tile 8 of a half section with 8 tiles.
void kernel_main() {
    compute_kernel_hw_startup(0, 16);
    copy_init(0);
    cb_wait_front(0, 1);
    cb_reserve_back(16, 1);
    tile_regs_acquire();
    copy_tile(0, 0, 7);
    mask_tile_init();
    mask_tile(7, 8);
    tile_regs_commit();
    tile_regs_wait();
    pack_tile(7, 16);
    tile_regs_release();
    cb_push_back(16, 1);
    cb_pop_front(0, 1);
}
