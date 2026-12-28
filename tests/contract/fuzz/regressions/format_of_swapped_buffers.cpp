#include <utility>
#include "api/compute/common.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "api/compute/pack.h"
#include "api/compute/reconfig_data_format.h"
#include "api/compute/tile_move_copy.h"
// Buffers 17, 18 and 19 have one format. The packer is configured for one of the swapped buffers and writes to 19.
void copy_to(uint32_t out) {
    cb_wait_front(0, 1);
    tile_regs_acquire();
    copy_tile(0, 0, 0);
    tile_regs_commit();
    cb_reserve_back(out, 1);
    tile_regs_wait();
    pack_tile(0, out);
    tile_regs_release();
    cb_push_back(out, 1);
    cb_pop_front(0, 1);
}
void kernel_main() {
    uint32_t previous = 17;
    uint32_t current = 18;
    compute_kernel_hw_startup(0, 16);
    copy_init(0);
    for (uint32_t i = 0; i < 1000; ++i) {
        pack_reconfig_data_format(16);
        copy_to(16);
        pack_reconfig_data_format(current);
        copy_to(19);
        std::swap(previous, current);
    }
}
