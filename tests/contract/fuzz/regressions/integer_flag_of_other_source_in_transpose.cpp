#include "api/compute/common.h"
#include "api/compute/transpose.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 2, 16);
    transpose_init(0);
    cb_wait_front(0, 1);
    tile_regs_acquire();
    transpose_tile(0, 0, 0);
    tile_regs_commit();
    cb_pop_front(0, 1);
}
