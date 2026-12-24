#pragma once

#include <cstring>

#if defined(LLK_SAN_ENABLE)
alignas(16) inline unsigned char storage[1024];
llk::san::State* const llk::san::state{reinterpret_cast<llk::san::State*>(storage)};
extern "C" {
std::uint32_t reported[4096];
std::uint32_t open_verdicts[4096];
std::uint32_t mutable_input[16];
std::uint32_t script[16];
std::uint32_t script_position;
[[gnu::noinline]] std::uint32_t next_value() { return script[script_position++ % 16]; }
}

/** Runs `kernel` on `runs` pseudo-random inputs below `bound` and prints the lines that the monitor reported. */
inline void Exercise(
    const char* const name,
    void (*const kernel)(),
    const std::uint32_t bound,
    const std::uint32_t runs,
    const bool is_last = false) {
    std::memset(reported, 0, sizeof(reported));
    std::memset(open_verdicts, 0, sizeof(open_verdicts));
    std::uint64_t random{88172645463325252ULL};
    const auto next{[&] {
        random ^= random << 13;
        random ^= random >> 7;
        random ^= random << 17;
        return static_cast<std::uint32_t>((random >> 16) % bound);
    }};
    for (std::uint32_t run{0}; run < runs; ++run) {
        std::memset(storage, 0, sizeof(storage));
        script_position = 0;
        for (std::uint32_t i{0}; i < 16; ++i) {
            mutable_input[i] = next();
            script[i] = next();
        }
        kernel();
    }
    const auto print{[](const std::uint32_t* const counts) {
        const char* separator{""};
        for (std::uint32_t line{0}; line < 4096; ++line) {
            if (counts[line] != 0) {
                std::printf("%s\"%u\": %u", separator, line, counts[line]);
                separator = ", ";
            }
        }
    }};
    std::printf("\"%s\": {\"reported\": {", name);
    print(reported);
    std::printf("}, \"undecided\": {");
    print(open_verdicts);
    std::printf("}}%s\n", is_last ? "" : ",");
}
#endif
