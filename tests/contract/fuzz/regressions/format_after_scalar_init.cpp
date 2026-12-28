#include "api/compute/bcast.h"
#include "api/compute/common.h"
#include "api/compute/reconfig_data_format.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    unary_bcast_init<BroadcastType::SCALAR>(0);
    reconfig_data_format(2, 2);
    cb_wait_front(2, 1);
    tile_regs_acquire();
    unary_bcast<BroadcastType::SCALAR>(2, 0, 0);
    tile_regs_commit();
    cb_pop_front(2, 1);
}
