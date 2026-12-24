#pragma once

#include <type_traits>

/**
 * Replacement for TT-Metal's llk_assert.h while tt-contract-check parses a kernel.
 *
 * Every asserted condition becomes an argument of a marker call, so that the analyzer can decide it. The texts of the
 * condition and of the message are passed along for diagnostics.
 */
namespace ttkl::marker {

void Assertion(bool condition, const char* condition_text, const char* message) noexcept;

}  // namespace ttkl::marker

inline bool llk_assert_fp32_dest_acc_en = false;

#define LLK_ASSERT(condition, message) ttkl::marker::Assertion(static_cast<bool>(condition), #condition, message)

/** Keeps assignments to assertion state and drops blocks that read configuration registers back. */
#define LLK_ASSERT_BLOCK(block_call)                                      \
    do {                                                                  \
        if constexpr (std::is_lvalue_reference_v<decltype((block_call))>) \
            (void)(block_call);                                           \
    } while (false)
#define LLK_PANIC(condition, message) LLK_ASSERT(!(condition), message)
#define LLK_ASSERT_FP32_DEST_ACC_EN_MATCHES(is_fp32_dest_acc_en) \
    LLK_ASSERT(((is_fp32_dest_acc_en) == llk_assert_fp32_dest_acc_en), "")
