#include "api/compute/common.h"
#include "api/compute/tile_move_copy.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 16);
    copy_init(0);
    cb_wait_front(0, 3);
    tile_regs_acquire();
    copy_block(0, 0, 0, 3);
    tile_regs_commit();
    cb_pop_front(0, 3);
}
