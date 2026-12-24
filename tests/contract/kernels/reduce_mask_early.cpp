#include <cstdint>

#include "api/compute/common.h"
#include "api/compute/compute_kernel_api.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "api/compute/pack.h"
#include "api/compute/reduce.h"
#include "api/compute/tile_move_copy.h"

namespace {

constexpr std::uint32_t kInput{0};
constexpr std::uint32_t kScaler{1};
constexpr std::uint32_t kOutput{16};

void pack_result() {
    tile_regs_commit();
    tile_regs_wait();
    cb_reserve_back(kOutput, 1);
    pack_tile(0, kOutput);
    cb_push_back(kOutput, 1);
    tile_regs_release();
}

}  // namespace

void kernel_main() {
    compute_kernel_hw_startup(kInput, kScaler, kOutput);
    copy_init(kInput);
    cb_wait_front(kInput, 1);
    cb_wait_front(kScaler, 1);
    tile_regs_acquire();
    copy_tile(kInput, 0, 0);
    reduce_init<PoolType::MAX, ReduceDim::REDUCE_COL>(kInput, kScaler, kOutput);
    pack_result();
    tile_regs_acquire();
    reduce_tile<PoolType::MAX, ReduceDim::REDUCE_COL>(kInput, kScaler, 0, 0, 0);
    pack_result();
    reduce_uninit(kInput);
    cb_pop_front(kInput, 1);
    cb_pop_front(kScaler, 1);
}
