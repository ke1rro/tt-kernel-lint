#include "api/compute/common.h"
#include "api/compute/reconfig_data_format.h"
#include "api/compute/transpose.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    transpose_init(0);
    reconfig_data_format(2, 2);
    cb_wait_front(2, 1);
    tile_regs_acquire();
    transpose_tile(2, 0, 0);
    tile_regs_commit();
    cb_pop_front(2, 1);
}
