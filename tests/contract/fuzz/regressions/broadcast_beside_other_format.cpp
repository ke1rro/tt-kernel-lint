#include "api/compute/bcast.h"
#include "api/compute/common.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 2, 16);
    unary_bcast_init<BroadcastType::COL>(0);
    cb_wait_front(0, 1);
    tile_regs_acquire();
    unary_bcast<BroadcastType::COL>(0, 0, 0);
    tile_regs_commit();
    cb_pop_front(0, 1);
}
