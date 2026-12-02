#include "ttkl/kernel_api/rules_db.hpp"

#include <cstddef>
#include <optional>
#include <string_view>

#include <gtest/gtest.h>

#include "ttkl/kernel_api/common.hpp"
#include "ttkl/kernel_api/rule.hpp"

namespace tt::lint {
namespace {

[[nodiscard]] const Instruction& Find(std::string_view name) {
    const Instruction* instruction{FindInstruction(name)};
    EXPECT_NE(instruction, nullptr) << name;
    return instruction != nullptr ? *instruction : kInstructions.front();
}

TEST(KernelApiTest, FindsInstructionsByName) {
    const Instruction& add_tiles{Find("add_tiles")};
    EXPECT_EQ(add_tiles.name, "add_tiles");
    EXPECT_EQ(add_tiles.header, "api/compute/eltwise_binary.h");
    EXPECT_EQ(add_tiles.kind, InstructionKind::kOp);
    EXPECT_TRUE(add_tiles.RunsOnThread(ThreadKind::kUnpack));
    EXPECT_TRUE(add_tiles.RunsOnThread(ThreadKind::kMath));
    EXPECT_FALSE(add_tiles.RunsOnThread(ThreadKind::kPack));

    EXPECT_EQ(FindInstruction("no_such_api"), nullptr);
    EXPECT_EQ(FindInstruction(""), nullptr);
}

TEST(KernelApiTest, FindsEveryInstructionAtItsOwnIndex) {
    for (std::size_t index{0}; index < kInstructions.size(); ++index) {
        const Instruction& instruction{kInstructions[index]};
        EXPECT_EQ(FindInstruction(instruction.name), &instruction) << instruction.name;
        EXPECT_EQ(&InstructionAt(static_cast<InstructionId>(index)), &instruction) << instruction.name;
    }
}

TEST(KernelApiTest, CrossReferencesPointAtTheNamedInstructions) {
    const Instruction& reduce_init{Find("reduce_init")};
    ASSERT_EQ(reduce_init.uninits.size(), 1U);
    EXPECT_EQ(InstructionAt(reduce_init.uninits[0]).name, "reduce_uninit");

    const Instruction& acquire{Find("tile_regs_acquire")};
    ASSERT_EQ(acquire.pairs.size(), 1U);
    const Instruction& commit{InstructionAt(acquire.pairs[0])};
    EXPECT_EQ(commit.name, "tile_regs_commit");

    bool links_back{false};
    for (const InstructionId partner : commit.pairs) {
        links_back = links_back || &InstructionAt(partner) == &acquire;
    }
    EXPECT_TRUE(links_back);
}

TEST(KernelApiTest, FindsExuModesByName) {
    EXPECT_EQ(FindExuMode("clean"), ExuModeId::kClean);
    EXPECT_EQ(FindExuMode("no_such_mode"), std::nullopt);
    EXPECT_EQ(ExuModeName(static_cast<ExuModeId>(60000)), "unknown");

    for (std::size_t index{0}; index < kExuModeCount; ++index) {
        const auto mode{static_cast<ExuModeId>(index)};
        EXPECT_EQ(FindExuMode(ExuModeName(mode)), mode) << ExuModeName(mode);
    }
}

TEST(KernelApiTest, MatchesExuRequirements) {
    const ExuModeId add{*FindExuMode("add")};
    EXPECT_TRUE(MatchesExuRequirement(ExuModeId::kUninit, false, ExuModeId::kUninit));
    EXPECT_FALSE(MatchesExuRequirement(ExuModeId::kIdle, false, ExuModeId::kUninit));
    EXPECT_TRUE(MatchesExuRequirement(add, true, ExuModeId::kStarted));
    EXPECT_FALSE(MatchesExuRequirement(ExuModeId::kUninit, false, ExuModeId::kStarted));
    EXPECT_TRUE(MatchesExuRequirement(add, false, ExuModeId::kClean));
    EXPECT_FALSE(MatchesExuRequirement(add, true, ExuModeId::kClean));
    EXPECT_TRUE(MatchesExuRequirement(add, true, add));
    EXPECT_FALSE(MatchesExuRequirement(ExuModeId::kIdle, false, add));
}

TEST(KernelApiTest, ChecksTransitionsAndArguments) {
    const ExuModeId add{*FindExuMode("add")};
    const ExuModeId mul{*FindExuMode("mul")};
    const Instruction& add_tiles{Find("add_tiles")};
    ASSERT_FALSE(add_tiles.exu.empty());
    EXPECT_TRUE(add_tiles.exu[0].Matches(add, false));
    EXPECT_FALSE(add_tiles.exu[0].Matches(mul, false));
    EXPECT_EQ(add_tiles.FindArgIndex(ArgRole::kIcb0), 0);
    EXPECT_EQ(add_tiles.FindArgIndex(ArgRole::kIdst), 4);
    EXPECT_EQ(add_tiles.FindArgIndex(ArgRole::kOcb), std::nullopt);

    EXPECT_EQ(InitialExuMode(ExuUnit::kFpu), ExuModeId::kUninit);
    EXPECT_EQ(InitialExuMode(ExuUnit::kNocRdState), ExuModeId::kIdle);
    EXPECT_EQ(InitialResourceState(ResourceKind::kDstMath), ResourceState::kFree);
}

TEST(KernelApiTest, RecordsHaveNoInteriorPadding) {
    if constexpr (sizeof(void*) == 8) {
        EXPECT_EQ(sizeof(ExuTransition), 24U);
        EXPECT_EQ(sizeof(Instruction), 136U);
    }
}

}  // namespace
}  // namespace tt::lint
