#include "api/compute/common.h"
#include "api/compute/eltwise_binary.h"
#include "api/compute/reconfig_data_format.h"
#include "api/compute/tile_move_copy.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 0, 16);
    copy_init(0);
    cb_wait_front(0, 1);
    tile_regs_acquire();
    copy_tile(0, 0, 0);
    reconfig_data_format_srca(2);
    reconfig_data_format_srcb(0);
    add_reuse_dest_init<EltwiseBinaryReuseDestType::DEST_TO_SRCA>(0);
    add_reuse_dest_tiles<EltwiseBinaryReuseDestType::DEST_TO_SRCA>(0, 0, 0);
    tile_regs_commit();
    cb_pop_front(0, 1);
}
