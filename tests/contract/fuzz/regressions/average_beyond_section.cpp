#include "api/compute/common.h"
#include "api/compute/compute_kernel_api.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "api/compute/eltwise_unary/fill.h"
#include "api/compute/pack.h"
#include "api/compute/ema.h"
void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    tile_regs_acquire();
    ema_init(1, 1);
    ema_clear_previous_output();
    ema_tile(7);
    tile_regs_commit();
    tile_regs_wait();
    tile_regs_release();
}
