#include <cstdint>

#include "api/compute/common.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "llk_assert.h"

void kernel_main() {
    constexpr std::uint32_t kFaces{4};
    compute_kernel_hw_startup(0, 1, 16);
    UNPACK((LLK_ASSERT(kFaces == 4, "the unpacker reads whole tiles")));
    MATH((LLK_ASSERT(kFaces == 4, "the math unit computes whole tiles")));
    PACK((LLK_ASSERT(kFaces == 4, "the packer writes whole tiles")));
}
