#include <cstdint>

#include "api/compute/common.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "api/compute/pack.h"
#include "api/compute/reconfig_data_format.h"
#include "api/compute/reduce.h"

namespace {

constexpr std::uint32_t kInput{0};
constexpr std::uint32_t kScaler{1};
constexpr std::uint32_t kOutput{16};

}  // namespace

void kernel_main() {
    compute_kernel_hw_startup(kInput, kScaler, kOutput);
    reconfig_data_format(kInput, kScaler);
    reduce_init<PoolType::MAX, ReduceDim::REDUCE_ROW>(kInput, kScaler, kOutput);
    cb_wait_front(kInput, 1);
    cb_wait_front(kScaler, 1);
    tile_regs_acquire();
    reduce_tile<PoolType::MAX, ReduceDim::REDUCE_ROW>(kInput, kScaler, 0, 0, 0);
    tile_regs_commit();
    tile_regs_wait();
    cb_reserve_back(kOutput, 1);
    pack_tile(0, kOutput);
    cb_push_back(kOutput, 1);
    tile_regs_release();
    reduce_uninit();
    cb_pop_front(kInput, 1);
    cb_pop_front(kScaler, 1);
}
