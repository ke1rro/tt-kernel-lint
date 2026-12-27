#include "api/compute/common.h"
#include "api/compute/reconfig_data_format.h"
#include "api/compute/tilize.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 16);
    tilize_init(0, 1, 16);
    reconfig_data_format_srca(2);
    cb_wait_front(2, 1);
    cb_reserve_back(16, 1);
    tilize_block(2, 1, 16);
    cb_push_back(16, 1);
    cb_pop_front(2, 1);
    tilize_uninit(2, 16);
}
