#include "api/compute/common.h"
#include "api/compute/eltwise_unary/fill.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    tile_regs_acquire();
    fill_tile(0, 2.0f);
    tile_regs_commit();
}
