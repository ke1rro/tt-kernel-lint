#pragma once

#include <type_traits>

namespace ttc::lowered {

/** Marks an assertion in the generated IR. */
void Assertion(bool condition) noexcept;

}  // namespace ttc::lowered

inline bool llk_assert_fp32_dest_acc_en = false;

#define LLK_ASSERT(condition, message) ttc::lowered::Assertion(static_cast<bool>(condition))

/** Keeps assignments to assertion state and drops blocks that read configuration registers back. */
#define LLK_ASSERT_BLOCK(block_call)                                      \
    do {                                                                  \
        if constexpr (std::is_lvalue_reference_v<decltype((block_call))>) \
            (void)(block_call);                                           \
    } while (false)
#define LLK_PANIC(condition, message) LLK_ASSERT(!(condition), message)
#define LLK_ASSERT_FP32_DEST_ACC_EN_MATCHES(is_fp32_dest_acc_en) \
    LLK_ASSERT(((is_fp32_dest_acc_en) == llk_assert_fp32_dest_acc_en), "")
