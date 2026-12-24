#include "api/compute/common.h"
#include "api/compute/tile_move_copy.h"
#include "api/compute/topk.h"
#include "api/compute/eltwise_binary_sfpu.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    copy_init(0);
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    topk_tile_init();
    tile_regs_acquire();
    copy_tile(0, 0, 0);
    copy_tile(1, 0, 1);
    le_binary_tile(0, 1, 0);
    tile_regs_commit();
}
