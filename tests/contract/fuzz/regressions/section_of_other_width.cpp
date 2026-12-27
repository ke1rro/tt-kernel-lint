#include "api/compute/common.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "api/compute/pack.h"
#include "api/compute/tile_move_copy.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 16);
    cb_wait_front(0, 1);
    cb_reserve_back(16, 1);
    set_fp32_dest_acc<!DST_ACCUM_MODE>();
    copy_init<!DST_ACCUM_MODE>(0);
    tile_regs_acquire();
    copy_tile<!DST_ACCUM_MODE>(0, 0, DST_ACCUM_MODE ? 5 : 3);
    tile_regs_commit();
    tile_regs_wait();
    pack_tile(DST_ACCUM_MODE ? 5 : 3, 16);
    tile_regs_release();
    restore_fp32_dest_acc<!DST_ACCUM_MODE>();
    cb_pop_front(0, 1);
    cb_push_back(16, 1);
}
