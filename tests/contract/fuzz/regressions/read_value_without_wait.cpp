#include "api/compute/common.h"
#include "api/compute/pack.h"
#include "api/compute/tile_move_copy.h"
#include "api/compute/cb_api.h"
// Reads tile 5 of CB 1 without any cb_wait_front on it.
void kernel_main() {
    compute_kernel_hw_startup(0, 16);
    copy_init(0);
    cb_wait_front(0, 1);
    cb_reserve_back(16, 1);
    const uint32_t v = read_tile_value(1, 5, 0);
    tile_regs_acquire();
    copy_tile(0, 0, v & 1);
    tile_regs_commit();
    tile_regs_wait();
    pack_tile(v & 1, 16);
    tile_regs_release();
    cb_push_back(16, 1);
    cb_pop_front(0, 1);
}
