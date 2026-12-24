#include "api/compute/common.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "api/compute/pack.h"
#include "api/compute/tile_move_copy.h"
// The pack thread waits for two sections of Dst in each iteration, the math thread fills one.
void kernel_main() {
    compute_kernel_hw_startup(0, 16);
    copy_init(0);
    for (;;) {
        cb_wait_front(0, 1);
        cb_reserve_back(16, 2);
        tile_regs_acquire();
        copy_tile(0, 0, 0);
        tile_regs_commit();
        tile_regs_wait();
        pack_tile(0, 16);
        tile_regs_release();
        tile_regs_wait();
        pack_tile(0, 16);
        tile_regs_release();
        cb_push_back(16, 2);
        cb_pop_front(0, 1);
    }
}
