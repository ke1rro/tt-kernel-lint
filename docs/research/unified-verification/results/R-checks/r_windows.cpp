#include "r_kernel.hpp"

KERNEL(opaque_result) {
    std::uint32_t granted{8};
    H(window_open<DestSection>(0, 1));
#pragma clang loop unroll(disable)
    for (std::uint32_t i{0};; ++i) {
        const std::uint32_t value{next_value()};
        H(window_drop<DestSection>(0));
        H(window_open<DestSection>(0, granted));
        if (value != 0) {
            H(window_use<DestSection>(0, 4));
            H(window_drop<DestSection>(0));
            return;
        }
        if (input[i & 15] != 0) {
            granted = granted == 8 ? 7 : 1;
        }
    }
}

KERNEL(stale_condition) {
    std::uint32_t limit{3};
    H(window_open<ReadableTiles>(0, 1));
    if (input[0] != 0) {
        H(window_open<ReadableTiles>(1, 1));
        limit = 8;
    }
    bool is_armed{false};
#pragma clang loop unroll(disable)
    for (std::uint32_t i{1}; i < 16; ++i) {
        const std::uint32_t buffer{input[i] & 1};
        if (is_armed) {
            H(window_use<ReadableTiles>(buffer, 0));
        }
        if (buffer * 5 + 2 >= limit) {
            return;
        }
        H(window_open<ReadableTiles>(2, 1));
        is_armed |= input[i ^ 8] > 1;
    }
}

extern "C" const std::uint8_t small_input[4];

KERNEL(narrow_count) {
    const auto count{static_cast<std::uint8_t>(small_input[input[0] & 3] | 0x80U)};
    H(window_open<ReadableTiles>(0, count));
    H(window_use<ReadableTiles>(0, 300));
    H(window_cover<ReadableTiles>(0, 300));
}

KERNEL(wide_switch) {
    const std::uint64_t value{(static_cast<std::uint64_t>(input[0]) << 32) | input[1]};
    H(window_open<ReadableTiles>(0, 1));
    switch (value) {
        case 0x100000000ULL: H(window_open<ReadableTiles>(1, 1)); break;
        case 0: H(window_open<ReadableTiles>(2, 1)); break;
        default: return;
    }
    for (std::uint32_t i{2}; i < 8 && input[i] != 0; ++i) {
        H(window_open<ReadableTiles>(3, i));
    }
    switch (value) {
        case 0: H(window_use<ReadableTiles>(0, 0)); break;
        case 7: H(window_use<ReadableTiles>(0, 0)); break;
        case 9: H(window_use<ReadableTiles>(1, 0)); break;
        default: H(window_use<ReadableTiles>(0, 5)); break;
    }
}

KERNEL(large_count) {
    H(window_open<ReadableTiles>(0, 100000));
    for (std::uint32_t i{0}; input[i & 15] != 0; ++i) {
        H(window_close<ReadableTiles>(0, 1));
    }
}

KERNEL(held_wraps) {
    H(window_open<ReadableTiles>(0, 70000));
    H(window_use<ReadableTiles>(0, 5000));
}

#if defined(LLK_SAN_ENABLE)
extern "C" {
extern const std::uint32_t input[16] __attribute__((alias("mutable_input")));
const std::uint8_t small_input[4]{1, 2, 3, 4};
}
#endif
#include "r_main.hpp"
#if defined(LLK_SAN_ENABLE)
int main() {
    std::printf("{");
    Exercise("k_opaque_result", k_opaque_result, 2, 64);
    Exercise("k_stale_condition", k_stale_condition, 3, 256);
    Exercise("k_narrow_count", k_narrow_count, 256, 64);
    Exercise("k_wide_switch", k_wide_switch, 2, 64);
    Exercise("k_held_wraps", k_held_wraps, 2, 1, true);
    std::printf("}\n");
}
#endif
