#include <cstdint>
#include <cstdlib>
#include <cstdio>

#include "sanitizer/api.h"

using ttc::DestSection;
using ttc::ReadableTiles;

extern "C" std::uint32_t runtime_argument(std::uint32_t index);
extern "C" const std::uint32_t loaded_arguments[16];

#define KERNEL extern "C" [[gnu::noinline]] void

KERNEL stale_counter() {
    llk::san::thread_init();
    const std::uint32_t n{runtime_argument(0) & 0xffU};
    llk::san::window_open<DestSection>(0, n);
    for (std::uint32_t i{runtime_argument(2) & 0xffU}; i < n; ++i) {
        llk::san::window_use<DestSection>(0, i);
        llk::san::window_drop<DestSection>(0);
        llk::san::window_open<DestSection>(0, i + 1);
    }
}

KERNEL growing_window() {
    llk::san::thread_init();
    const std::uint32_t n{runtime_argument(0) & 0xffU};
    llk::san::window_open<ReadableTiles>(0, n);
    for (std::uint32_t i{0}; i <= n; ++i) {
        if (i == n) {
            llk::san::window_open<ReadableTiles>(0, n + 1);
        }
        llk::san::window_use<ReadableTiles>(0, i);
    }
}

[[gnu::noinline]] void drop_recursively(const std::uint32_t depth) {
    if (depth != 0) {
        llk::san::window_drop<DestSection>(0);
        drop_recursively(depth - 1 + runtime_argument(1));
        asm volatile("" ::: "memory");
    }
}

KERNEL recursive_drop() {
    llk::san::thread_init();
    llk::san::window_open<DestSection>(0, 8);
    drop_recursively(1);
    llk::san::window_use<DestSection>(0, 0);
}

template <std::uint32_t... I>
[[gnu::always_inline]] inline void select_arguments(std::integer_sequence<std::uint32_t, I...>) {
    (llk::san::window_open<ReadableTiles>(I, runtime_argument(I) != 0 ? 1 : 2), ...);
}

KERNEL selects_4() { select_arguments(std::make_integer_sequence<std::uint32_t, 4>{}); }
KERNEL selects_8() { select_arguments(std::make_integer_sequence<std::uint32_t, 8>{}); }
KERNEL selects_12() { select_arguments(std::make_integer_sequence<std::uint32_t, 12>{}); }
KERNEL selects_16() { select_arguments(std::make_integer_sequence<std::uint32_t, 16>{}); }

template <std::uint32_t... I>
[[gnu::always_inline]] inline void select_loaded(std::integer_sequence<std::uint32_t, I...>) {
    (llk::san::window_open<ReadableTiles>(I, loaded_arguments[I] != 0 ? 1 : 2), ...);
}
KERNEL loaded_selects_4() {
    select_loaded(std::make_integer_sequence<std::uint32_t, 4>{});
    llk::san::window_use<ReadableTiles>(0, 0);
}
KERNEL loaded_selects_8() {
    select_loaded(std::make_integer_sequence<std::uint32_t, 8>{});
    llk::san::window_use<ReadableTiles>(0, 0);
}
KERNEL loaded_selects_16() {
    select_loaded(std::make_integer_sequence<std::uint32_t, 16>{});
    llk::san::window_use<ReadableTiles>(0, 0);
}

KERNEL loaded_stale_counter() {
    llk::san::thread_init();
    const std::uint32_t n{loaded_arguments[0] & 0xffU};
    llk::san::window_open<DestSection>(0, n);
    for (std::uint32_t i{loaded_arguments[2] & 0xffU}; i < n; ++i) {
        llk::san::window_use<DestSection>(0, i);
        llk::san::window_drop<DestSection>(0);
        llk::san::window_open<DestSection>(0, i + 1);
    }
}

KERNEL loaded_growing_window() {
    llk::san::thread_init();
    const std::uint32_t n{loaded_arguments[0] & 0xffU};
    llk::san::window_open<ReadableTiles>(0, n);
    for (std::uint32_t i{0}; i <= n; ++i) {
        if (i == n) {
            llk::san::window_open<ReadableTiles>(0, n + 1);
        }
        llk::san::window_use<ReadableTiles>(0, i);
    }
}

KERNEL loaded_overrun() {
    llk::san::thread_init();
    const std::uint32_t n{loaded_arguments[0] & 0xffU};
    llk::san::window_open<ReadableTiles>(0, n);
    for (std::uint32_t i{0}; i <= n; ++i) {
        llk::san::window_use<ReadableTiles>(0, i);
    }
}

KERNEL loaded_exact() {
    llk::san::thread_init();
    const std::uint32_t n{loaded_arguments[0] & 0xffU};
    llk::san::window_open<ReadableTiles>(0, n);
    for (std::uint32_t i{0}; i < n; ++i) {
        llk::san::window_use<ReadableTiles>(0, i);
    }
}

#if defined(LLK_SAN_ENABLE)
extern "C" const std::uint32_t loaded_arguments[16]{};
namespace {
alignas(16) unsigned char storage[1024];
std::uint32_t arguments[16];
}  // namespace

llk::san::State* const llk::san::state{reinterpret_cast<llk::san::State*>(storage)};
extern "C" std::uint32_t runtime_argument(const std::uint32_t index) { return arguments[index]; }

int main() {
    const auto run{[](const char* const name, void (*const kernel)(), const std::uint32_t n) {
        arguments[0] = n;
        kernel();
        const auto& log{llk::san::detail::Region().logs[COMPILE_FOR_TRISC]};
        std::printf("%s %u %u %u\n", name, n, log.count, log.undecided);
    }};
    for (const std::uint32_t n : {1U, 2U, 3U, 9U, 20U}) {
        run("stale_counter", stale_counter, n);
        run("growing_window", growing_window, n);
    }
    run("recursive_drop", recursive_drop, 0);
}
#endif
