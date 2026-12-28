#include <cstdint>

#define REDUCE_OP PoolType::MAX
#define REDUCE_DIM ReduceDim::REDUCE_COL

#include "api/compute/common.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "api/compute/pack.h"
#include "api/compute/reduce.h"
#include "api/compute/tile_move_copy.h"
#include "api/compute/tilize.h"

namespace {

constexpr std::uint32_t kInput{0};
constexpr std::uint32_t kScaler{1};
constexpr std::uint32_t kOutput{16};
constexpr std::uint32_t kWidth{2};

void Pack() {
    tile_regs_commit();
    tile_regs_wait();
    cb_reserve_back(kOutput, kWidth);
    for (std::uint32_t tile{0}; tile < kWidth; ++tile) {
        pack_tile(tile, kOutput);
    }
    cb_push_back(kOutput, kWidth);
    tile_regs_release();
}

}  // namespace

void kernel_main() {
    compute_kernel_hw_startup(kInput, kScaler, kOutput);
    cb_wait_front(kInput, kWidth);
    cb_wait_front(kScaler, 1);
    tilizeA_B_reduce_init<true>(kInput, kScaler, kWidth);
    tile_regs_acquire();
    unpack_tilizeA_B_block<true, true>(kInput, kScaler, kWidth, 0);
    for (std::uint32_t tile{0}; tile < kWidth; ++tile) {
        reduce_tile_math<REDUCE_OP, REDUCE_DIM>(tile);
    }
    Pack();
    unpack_tilizeA_B_uninit(kInput);

    copy_init(kInput);
    tile_regs_acquire();
    for (std::uint32_t tile{0}; tile < kWidth; ++tile) {
        copy_tile(kInput, tile, tile);
    }
    Pack();
    cb_pop_front(kInput, kWidth);
    cb_pop_front(kScaler, 1);
}
