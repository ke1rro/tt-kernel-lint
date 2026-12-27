#include "api/compute/common.h"
#include "api/compute/bcast.h"
#include "api/compute/eltwise_binary.h"
#include "api/compute/reconfig_data_format.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    reconfig_data_format(2, 2);
    unary_bcast_init<BroadcastType::COL>(2);
    cb_wait_front(2, 1);
    tile_regs_acquire();
    unary_bcast<BroadcastType::COL>(2, 0, 0);
    tile_regs_commit();
    cb_pop_front(2, 1);
    reconfig_data_format(0, 1);
    add_init(0, 1);
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    tile_regs_acquire();
    add_tiles(0, 1, 0, 0, 0);
    tile_regs_commit();
    cb_pop_front(0, 1);
    cb_pop_front(1, 1);
}
