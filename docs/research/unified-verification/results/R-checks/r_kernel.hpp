#pragma once

#include <cstdint>
#include <cstdio>

#include "sanitizer/api.h"

using ttc::CalleeHooks;
using ttc::DestSection;
using ttc::ReadableTiles;
using ttc::WritableTiles;

extern "C" {
/** Kernel inputs that the compiler cannot see. */
extern const std::uint32_t input[16];
/** Returns the next scripted value. It has no body in the analyzed module. */
std::uint32_t next_value();
}

#define KERNEL(name) extern "C" [[gnu::noinline]] void k_##name()

#if defined(LLK_SAN_ENABLE)
extern "C" {
extern std::uint32_t reported[4096];
extern std::uint32_t open_verdicts[4096];
}
/** Runs one hook and stores under the source line whether the monitor reported or could not decide. */
#define H(...)                                                                \
    do {                                                                      \
        const auto& log_{llk::san::detail::Region().logs[COMPILE_FOR_TRISC]}; \
        const std::uint32_t reports_{log_.count}, undecided_{log_.undecided}; \
        llk::san::__VA_ARGS__;                                                \
        reported[__LINE__] += log_.count != reports_;                         \
        open_verdicts[__LINE__] += log_.undecided != undecided_;              \
    } while (false)
#else
#define TEXT_(line) #line
#define TEXT(line) TEXT_(line)
/** Emits one hook. The markers keep the optimizer from merging equal hooks of different lines. */
#define H(...)                                    \
    do {                                          \
        asm volatile("# before " TEXT(__LINE__)); \
        llk::san::__VA_ARGS__;                    \
        asm volatile("# after " TEXT(__LINE__));  \
    } while (false)
#endif
