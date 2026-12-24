#include "api/compute/common.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "api/compute/pack.h"
#include "api/compute/tile_move_copy.h"
// The last iteration writes to another buffer. Each iteration reserves the buffer that it writes.
void kernel_main() {
    constexpr uint32_t kCount = 1000;
    compute_kernel_hw_startup(0, 16);
    copy_init(0);
    for (uint32_t i = 0; i < kCount; ++i) {
        const uint32_t out = i == kCount - 1 ? 18 : 16;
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
}
