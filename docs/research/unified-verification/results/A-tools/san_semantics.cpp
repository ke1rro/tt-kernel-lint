#include "sanitizer/api.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <string_view>

namespace llk::san {
static State thread_state{};
State* const state{&thread_state};
}  // namespace llk::san

using namespace llk::san;

namespace {

using Unary = OperationUnpackUnary;
using Binary = OperationUnpackBinary;
using Tilize = OperationUnpackTilize;
using Unpack = Operand<Exu::Unpack>;
using Pack = Operand<Exu::Pack>;

constexpr Thread kUnpack{Thread::TRISC0};
constexpr Thread kMath{Thread::TRISC1};
constexpr Thread kPack{Thread::TRISC2};

void Reset() {
    thread_init<kUnpack>();
    thread_init<kMath>();
    thread_init<kPack>();
}

void InitTilize(const std::uint32_t block_ct_dim = 2) {
    init<Tilize, kUnpack>(StateVal<Tilize::BlockCtDim>(block_ct_dim), StateVal<Tilize::NarrowTile>(false));
}

void ExecuteTilize(const std::uint32_t block_ct_dim = 2) {
    execute<Tilize, kUnpack>(StateVal<Tilize::BlockCtDim>(block_ct_dim), StateVal<Tilize::NarrowTile>(false));
}

struct Case {
    std::string_view name;
    void (*run)();
};

constexpr Case kCases[]{
    {"control_execute_without_init", [] { ExecuteTilize(); }},
    {"control_operation_mismatch",
     [] {
         InitTilize();
         execute<Unary, kUnpack>();
     }},
    {"control_field_mismatch",
     [] {
         InitTilize(2);
         ExecuteTilize(3);
     }},
    {"valid_lifecycle",
     [] {
         InitTilize();
         ExecuteTilize();
         uninit<Tilize, kUnpack>();
     }},
    {"execute_after_uninit",
     [] {
         InitTilize();
         uninit<Tilize, kUnpack>();
         ExecuteTilize();
     }},
    {"execute_after_execute_and_uninit",
     [] {
         InitTilize();
         ExecuteTilize();
         uninit<Tilize, kUnpack>();
         ExecuteTilize();
     }},
    {"double_uninit",
     [] {
         InitTilize();
         uninit<Tilize, kUnpack>();
         uninit<Tilize, kUnpack>();
     }},
    {"missing_uninit_of_nonhoistable_before_other_init",
     [] {
         static_assert(Tilize::hoistable() == Hoistable::No);
         InitTilize();
         ExecuteTilize();
         init<Unary, kUnpack>();
         execute<Unary, kUnpack>();
     }},
    {"missing_uninit_of_nonhoistable_at_kernel_end",
     [] {
         InitTilize();
         ExecuteTilize();
         Reset();
     }},
    {"execute_with_field_never_given_to_init",
     [] {
         init<Tilize, kUnpack>(StateVal<Tilize::BlockCtDim>(2));
         ExecuteTilize(2);
     }},
    {"init_field_not_restated_by_execute",
     [] {
         init<Binary, kUnpack>(StateVal<Binary::BroadcastType>(0), StateVal<Binary::Transpose>(1));
         execute<Binary, kUnpack>(StateVal<Binary::BroadcastType>(0));
     }},
    {"execute_operand_never_configured",
     [] {
         InitTilize();
         execute<Tilize, kUnpack>(StateVal<Unpack::InputFormatA>(5));
     }},
    {"init_operand_never_configured",
     [] {
         init<Tilize, kUnpack>(StateVal<Unpack::InputFormatA>(5));
         execute<Tilize, kUnpack>();
     }},
    {"init_operand_differs_from_configured_no_execute",
     [] {
         configure<kUnpack>(StateVal<Unpack::InputFormatA>(1));
         init<Tilize, kUnpack>(StateVal<Unpack::InputFormatA>(2));
     }},
    {"init_operand_differs_from_configured_then_execute",
     [] {
         configure<kUnpack>(StateVal<Unpack::InputFormatA>(1));
         init<Tilize, kUnpack>(StateVal<Unpack::InputFormatA>(2));
         execute<Tilize, kUnpack>();
     }},
    {"reconfigure_after_init_before_execute",
     [] {
         configure<kUnpack>(StateVal<Unpack::InputFormatA>(1));
         init<Tilize, kUnpack>(StateVal<Unpack::InputFormatA>(1));
         reconfigure<kUnpack>(StateVal<Unpack::InputFormatA>(2));
         execute<Tilize, kUnpack>();
     }},
    {"reconfigure_away_and_back",
     [] {
         configure<kUnpack>(StateVal<Unpack::InputFormatA>(1));
         init<Tilize, kUnpack>(StateVal<Unpack::InputFormatA>(1));
         reconfigure<kUnpack>(StateVal<Unpack::InputFormatA>(2));
         reconfigure<kUnpack>(StateVal<Unpack::InputFormatA>(1));
         execute<Tilize, kUnpack>();
     }},
    {"init_before_any_configure_no_operands",
     [] {
         InitTilize();
         ExecuteTilize();
     }},
    {"reconfigure_without_configure",
     [] {
         reconfigure<kUnpack>(StateVal<Unpack::InputFormatA>(1));
         init<Tilize, kUnpack>(StateVal<Unpack::InputFormatA>(1));
         execute<Tilize, kUnpack>();
     }},
    {"configure_twice_with_different_values",
     [] {
         configure<kUnpack>(StateVal<Unpack::InputFormatA>(1));
         configure<kUnpack>(StateVal<Unpack::InputFormatA>(2));
     }},
    {"configure_between_init_and_execute_unrelated_field",
     [] {
         configure<kUnpack>(StateVal<Unpack::InputFormatA>(1));
         init<Tilize, kUnpack>(StateVal<Unpack::InputFormatA>(1));
         configure<kUnpack>(StateVal<Unpack::InputFormatA>(1), StateVal<Unpack::OutputFormatB>(9));
         execute<Tilize, kUnpack>();
     }},
    {"silent_zone_hides_violation",
     [] {
         LLK_SAN_FUNCTION();
         const SilentZone<kUnpack> zone;
         ExecuteTilize();
     }},
    {"silent_init_still_replaces_seated_operation",
     [] {
         InitTilize();
         {
             const SilentZone<kUnpack> zone;
             init<Unary, kUnpack>();
         }
         ExecuteTilize();
     }},
    {"silent_reconfigure_still_updates_operand",
     [] {
         configure<kUnpack>(StateVal<Unpack::InputFormatA>(1));
         init<Tilize, kUnpack>(StateVal<Unpack::InputFormatA>(1));
         {
             const SilentZone<kUnpack> zone;
             reconfigure<kUnpack>(StateVal<Unpack::InputFormatA>(2));
         }
         execute<Tilize, kUnpack>();
     }},
    {"thread_init_forgets_configured_state",
     [] {
         configure<kUnpack>(StateVal<Unpack::InputFormatA>(1));
         thread_init<kUnpack>();
         init<Tilize, kUnpack>(StateVal<Unpack::InputFormatA>(1));
         execute<Tilize, kUnpack>();
     }},
    {"thread_init_forgets_seated_operation",
     [] {
         InitTilize();
         thread_init<kUnpack>();
         ExecuteTilize();
     }},
    {"fpu_drift_from_srcb_format_invisible",
     [] {
         configure<kMath>(StateVal<Operand<Exu::Fpu>::Format>(1), StateVal<Operand<Exu::Sfpu>::Format>(1));
         init<OperationFpuEltwiseUnaryDatacopy, kMath>(StateVal<Operand<Exu::Fpu>::Format>(1));
         reconfigure<kMath>(StateVal<Operand<Exu::Sfpu>::Format>(2));
         execute<OperationFpuEltwiseUnaryDatacopy, kMath>(StateVal<Operand<Exu::Fpu>::Format>(1));
     }},
    {"previous_api_class_after_all_hooks",
     [] {
         configure<kUnpack>(StateVal<Unpack::InputFormatA>(1));
         InitTilize();
         ExecuteTilize();
         uninit<Tilize, kUnpack>();
         reconfigure<kUnpack>(StateVal<Unpack::InputFormatA>(1));
         std::fprintf(stderr, "previous=%u\n", static_cast<unsigned>(state->unpack.previous));
     }},
};

}  // namespace

int main(const int argc, const char* const* const argv) {
    if (argc != 2) {
        for (const Case& test_case : kCases) {
            std::printf("%.*s\n", static_cast<int>(test_case.name.size()), test_case.name.data());
        }
        return 0;
    }
    const std::string_view requested{argv[1]};
    const auto* const selected{std::find_if(std::begin(kCases), std::end(kCases), [requested](const Case& test_case) {
        return test_case.name == requested;
    })};
    if (selected == std::end(kCases)) {
        std::fprintf(stderr, "unknown case\n");
        return 2;
    }
    Reset();
    selected->run();
    std::fflush(stdout);
    return 0;
}
