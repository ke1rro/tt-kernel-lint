#include "api/compute/common.h"
#include "api/compute/pack.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    tile_regs_wait();
    cb_reserve_back(16, 1);
    pack_tile(0, 16);
    pack_tile(1, 16);
    cb_push_back(16, 1);
    tile_regs_release();
}
