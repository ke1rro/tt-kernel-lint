#include "api/compute/common.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "api/compute/pack.h"
#include "api/compute/reconfig_data_format.h"
#include "api/compute/tile_move_copy.h"
// The two output buffers take turns, and they have different formats. The packer is configured for the right one.
void kernel_main() {
    const uint32_t count = get_arg_val<uint32_t>(0);
    uint32_t current = 16;
    uint32_t next = 17;
    compute_kernel_hw_startup(0, 16);
    copy_init(0);
    for (uint32_t i = 0; i < count; ++i) {
        cb_wait_front(0, 1);
        cb_reserve_back(current, 1);
        pack_reconfig_data_format(current);
        tile_regs_acquire();
        copy_tile(0, 0, 0);
        tile_regs_commit();
        tile_regs_wait();
        pack_tile(0, current);
        tile_regs_release();
        cb_push_back(current, 1);
        cb_pop_front(0, 1);
        std::swap(current, next);
    }
}
