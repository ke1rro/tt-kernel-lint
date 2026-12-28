#include "api/compute/common.h"
#include "api/compute/pack.h"
#include "api/compute/tile_move_copy.h"
#include "api/compute/topk.h"
#include "api/compute/compute_kernel_api.h"
// topk_local_sort(6) works on Dst tiles 6, 7, 8 and 9 of a half section with 8 tiles.
void kernel_main() {
    compute_kernel_hw_startup(0, 16);
    copy_init(0);
    cb_wait_front(0, 1);
    cb_reserve_back(16, 1);
    tile_regs_acquire();
    copy_tile(0, 0, 6);
    copy_tile(0, 0, 7);
    topk_tile_init();
    topk_local_sort(6, 0, 4);
    tile_regs_commit();
    tile_regs_wait();
    pack_tile(6, 16);
    tile_regs_release();
    cb_push_back(16, 1);
    cb_pop_front(0, 1);
}
