#include "api/compute/common.h"
#include "api/compute/tile_move_copy.h"

void kernel_main() {
    compute_kernel_hw_startup(2, 16);
    copy_init(2);
    copy_init<!DST_ACCUM_MODE>(0);
    cb_wait_front(2, 1);
    tile_regs_acquire();
    copy_tile(2, 0, 0);
    tile_regs_commit();
    cb_pop_front(2, 1);
}
