#include "r_kernel.hpp"

extern "C" volatile std::uint32_t __instrn_buffer[];

#if defined(LLK_SAN_ENABLE)
extern "C" {
extern std::uint32_t wrong_value[4096];
extern std::uint32_t constants[16];
extern std::uint32_t replay[32];
}
#define MODEL(...) __VA_ARGS__
#else
#define MODEL(...)
#endif

/** SFPCONFIG of a programmable constant, in the encoding that the solver decodes. */
[[gnu::always_inline]] inline void WriteConstant(const std::uint32_t reg, const std::uint32_t value) {
    __instrn_buffer[0] = 0x91000000U | (value << 8) | (reg << 4);
    MODEL(constants[reg] = value;)
}
/** SFPMAD that reads `reg`. The model checks that it holds `expected`. */
[[gnu::always_inline]] inline void ReadConstant(
    const std::uint32_t reg, [[maybe_unused]] const std::uint32_t expected, [[maybe_unused]] const int line) {
    __instrn_buffer[0] = 0x84000000U | (reg << 16);
    MODEL(wrong_value[line] += constants[reg] != expected;)
}
/** REPLAY that records the next `length` words. The caller issues them, unless `with_words` is set. */
[[gnu::always_inline]] inline void Record(
    const std::uint32_t start,
    const std::uint32_t length,
    [[maybe_unused]] const std::uint32_t value,
    const bool with_words = true) {
    __instrn_buffer[0] = 0x04000001U | (start << 14) | (length << 4);
#pragma GCC unroll 32
    for (std::uint32_t i{0}; with_words && i < length; ++i) {
        __instrn_buffer[0] = 0x02000000U;
    }
    MODEL(for (std::uint32_t i{0}; i < length; ++i) replay[start + i] = value;)
}
[[gnu::always_inline]] inline void Play(
    const std::uint32_t start,
    const std::uint32_t length,
    [[maybe_unused]] const std::uint32_t expected,
    [[maybe_unused]] const int line) {
    __instrn_buffer[0] = 0x04000000U | (start << 14) | (length << 4);
    MODEL(for (std::uint32_t i{0}; i < length; ++i) wrong_value[line] += replay[start + i] != expected;)
}

inline void other_init() {
    LLK_CONTRACT(9, 0, 9, CalleeHooks::kPreserveUnits);
    WriteConstant(12, 9);
    Record(0, 8, 9);
}

inline void maybe_init(const bool is_needed) {
    LLK_CONTRACT(1, 0, 1, CalleeHooks::kPreserveUnits);
    if (is_needed) {
        WriteConstant(12, 1);
    }
}
inline void constant_user(const int line) {
    LLK_CONTRACT(1, 1, 0, CalleeHooks::kPreserveUnits);
    ReadConstant(12, 1, line);
}
KERNEL(conditional_load) {
    other_init();
    maybe_init(input[0] != 0);
    constant_user(__LINE__);
}

inline void runtime_word_user(const std::uint32_t reg, const int line) {
    LLK_CONTRACT(1, 1, 0, CalleeHooks::kPreserveUnits);
    __instrn_buffer[0] = input[1];
    MODEL(wrong_value[line] += constants[reg] != 1;)
}
KERNEL(undecodable_word) {
    other_init();
    runtime_word_user(12, __LINE__);
}

extern "C" void outlined_reader();
inline void outlined_user(const int line) {
    LLK_CONTRACT(1, 1, 0, CalleeHooks::kPreserveUnits);
    outlined_reader();
    MODEL(wrong_value[line] += constants[12] != 1;)
}
KERNEL(outlined_reader) {
    other_init();
    outlined_user(__LINE__);
}

inline void partial_record(const int line) {
    LLK_CONTRACT(1, 0, 8, CalleeHooks::kPreserveUnits);
    Record(0, 4, 1);
    Play(0, 8, 1, line);
}
KERNEL(partial_replay_cell) {
    other_init();
    partial_record(__LINE__);
}

inline void read_then_write(const int line) {
    LLK_CONTRACT(1, 0, 1, CalleeHooks::kPreserveUnits);
    ReadConstant(12, 1, line);
    WriteConstant(12, 1);
}
KERNEL(read_before_load) {
    other_init();
    read_then_write(__LINE__);
}

inline void recorded_init() {
    LLK_CONTRACT(1, 0, 17, CalleeHooks::kPreserveUnits);
    WriteConstant(12, 1);
    Record(8, 1, 1, false);
    __instrn_buffer[0] = 0x84000000U | (12U << 16);
}
inline void recorded_user(const int line) {
    LLK_CONTRACT(1, 16, 0, CalleeHooks::kPreserveUnits);
    Play(8, 1, 1, line);
    MODEL(wrong_value[line] += constants[12] != 1;)
}
KERNEL(constant_read_by_replay) {
    recorded_init();
    other_init();
    recorded_user(__LINE__);
}

KERNEL(control_wrong_owner) {
    maybe_init(true);
    other_init();
    constant_user(__LINE__);
}
KERNEL(control_right_owner) {
    other_init();
    maybe_init(true);
    constant_user(__LINE__);
}

#if defined(LLK_SAN_ENABLE)
extern "C" {
extern const std::uint32_t input[16] __attribute__((alias("mutable_input")));
volatile std::uint32_t __instrn_buffer[1];
std::uint32_t wrong_value[4096];
std::uint32_t constants[16];
std::uint32_t replay[32];
void outlined_reader() {}
}
#endif
#include "r_main.hpp"
#if defined(LLK_SAN_ENABLE)
int main() {
    const auto run{[](const char* const name, void (*const kernel)(), const bool is_last = false) {
        std::uint32_t reports{0};
        std::uint32_t wrong{0};
        for (std::uint32_t flag{0}; flag < 2; ++flag) {
            std::memset(storage, 0, sizeof(storage));
            std::memset(constants, 0, sizeof(constants));
            std::memset(replay, 0, sizeof(replay));
            std::memset(wrong_value, 0, sizeof(wrong_value));
            mutable_input[0] = flag;
            mutable_input[1] = 0x840c0000U;
            kernel();
            reports += llk::san::detail::Region().logs[1].count;
            for (const auto count : wrong_value) {
                wrong += count != 0;
            }
        }
        std::printf(
            "\"%s\": {\"monitor_reports\": %u, \"runs_with_wrong_register\": %u}%s\n",
            name,
            reports,
            wrong,
            is_last ? "" : ",");
    }};
    std::printf("{");
    run("k_conditional_load", k_conditional_load);
    run("k_undecodable_word", k_undecodable_word);
    run("k_outlined_reader", k_outlined_reader);
    run("k_partial_replay_cell", k_partial_replay_cell);
    run("k_read_before_load", k_read_before_load);
    run("k_constant_read_by_replay", k_constant_read_by_replay);
    run("k_control_wrong_owner", k_control_wrong_owner);
    run("k_control_right_owner", k_control_right_owner, true);
    std::printf("}\n");
}
#endif
