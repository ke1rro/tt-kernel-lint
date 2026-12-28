#include "api/compute/common.h"
#include "api/compute/eltwise_binary.h"
#include "api/compute/tilize.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    fast_tilize_init(0, 2, 16);
    cb_wait_front(0, 2);
    cb_reserve_back(16, 2);
    fast_tilize_block(0, 2, 16);
    cb_push_back(16, 2);
    cb_pop_front(0, 2);
    fast_tilize_uninit(0, 16, 2);
    add_init(0, 1);
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    tile_regs_acquire();
    add_tiles(0, 1, 0, 0, 0);
    tile_regs_commit();
    cb_pop_front(0, 1);
    cb_pop_front(1, 1);
}
