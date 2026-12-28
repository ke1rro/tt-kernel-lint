#include "api/compute/common.h"
#include "api/compute/reduce.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    reduce_init<PoolType::SUM, ReduceDim::REDUCE_ROW>(0, 1, 16);
    reduce_uninit();
    reduce_uninit();
}
