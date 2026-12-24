#include "api/compute/common.h"
#include "api/compute/eltwise_binary.h"
#include "api/compute/reconfig_data_format.h"

void kernel_main() {
    compute_kernel_hw_startup(2, 1, 16);
    add_init(1, 0);
    reconfig_data_format(0, 3);
    cb_wait_front(0, 1);
    cb_wait_front(3, 1);
    tile_regs_acquire();
    add_tiles(0, 3, 0, 0, 0);
    tile_regs_commit();
}
