#include "api/compute/common.h"
#include "api/compute/pack.h"
#include "api/compute/tile_move_copy.h"
// One path returns before the endless loop. In the loop, pack waits for two sections and math fills one.
void kernel_main() {
    compute_kernel_hw_startup(0, 16);
    copy_init(0);
    if (get_arg_val<uint32_t>(0) == 0) {
        return;
    }
    for (;;) {
        cb_wait_front(0, 1);
        cb_reserve_back(16, 2);
        tile_regs_acquire();
        copy_tile(0, 0, 0);
        tile_regs_commit();
        for (int i = 0; i < 2; ++i) {
            tile_regs_wait();
            pack_tile(0, 16);
            tile_regs_release();
        }
        cb_push_back(16, 2);
        cb_pop_front(0, 1);
    }
}
