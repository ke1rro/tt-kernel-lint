#include "ttkl/analysis/lowering_manager.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "llvm/Support/Error.h"

#include "ttkl/analysis/transfer_function.hpp"

namespace tt::lint {
namespace {

struct PairRule {
    std::string_view operation;
    std::string_view initializer;
};

constexpr auto kPairRules = std::to_array<PairRule>({
    {"add_tiles", "add_init"},
    {"sub_tiles", "sub_init"},
    {"mul_tiles", "mul_init"},
    {"matmul_tiles", "matmul_init"},
    {"copy_tile", "copy_init"},
    {"add_reuse_dest_tiles", "add_reuse_dest_init"},
    {"sub_reuse_dest_tiles", "sub_reuse_dest_init"},
    {"mul_reuse_dest_tiles", "mul_reuse_dest_init"},
    {"add_block", "add_init"},
    {"sub_block", "sub_init"},
    {"mul_block", "mul_init"},
    {"matmul_block", "matmul_block_init"},
});

}  // namespace

LoweringManager::LoweringManager() {
    std::vector<std::string> states{"none"};
    for (const PairRule& rule : kPairRules) {
        if (std::find(states.begin(), states.end(), rule.initializer) == states.end()) {
            states.emplace_back(rule.initializer);
        }
    }

    const AttributeId initializer{llvm::cantFail(fact_space_.AddAttribute("active initializer", states))};
    initial_facts_ = fact_space_.Singleton(initializer, 0);
    for (std::size_t index{1}; index < states.size(); ++index) {
        const auto state{static_cast<StateId>(index)};
        program_.events.push_back(EventSemantics{Reset(fact_space_, initializer, state), states[index], {}});
    }
    for (const PairRule& rule : kPairRules) {
        const auto required{
            static_cast<StateId>(std::find(states.begin(), states.end(), rule.initializer) - states.begin())};
        program_.events.push_back(
            EventSemantics{
                Identity(fact_space_),
                std::string{rule.operation},
                {{fact_space_.Singleton(initializer, required), initializer}}});
    }
}

}  // namespace tt::lint
