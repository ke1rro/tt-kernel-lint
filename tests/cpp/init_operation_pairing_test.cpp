#include "ttkl/check/checker.hpp"

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "clang/ASTMatchers/ASTMatchFinder.h"
#include "clang/ASTMatchers/ASTMatchers.h"
#include "clang/Serialization/PCHContainerOperations.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/Support/Error.h"

#include "ttkl/analysis/lowering_manager.hpp"
#include "ttkl/analysis/transfer_function.hpp"

namespace tt::lint {
namespace {

constexpr std::string_view kApiHeader{"/virtual/tt_metal/hw/inc/api/compute/api.h"};
constexpr std::string_view kKernelFile{"/virtual/kernels/kernel.cpp"};

// Stands in for the TT-Metal compute API: same namespace and names, declared under the compute API directory.
// copy_tile_init runs an initializer itself, as some real API functions do.
constexpr std::string_view kApiSource{R"(#pragma once
namespace ckernel {
inline void add_init(int, int) {}
inline void mul_init(int, int) {}
inline void copy_init(int) {}
inline void add_tiles(int, int) {}
inline void mul_tiles(int, int) {}
inline void copy_tile(int) {}
inline void copy_tile_init(int cb) { copy_init(cb); }
}  // namespace ckernel
using namespace ckernel;
volatile int flag = 0;
)"};

bool Lower(LoweringManager& manager, std::string_view kernel) {
    using namespace clang::ast_matchers;
    InitializationChecker checker{manager};
    MatchFinder finder;
    finder.addMatcher(functionDecl(isDefinition(), hasName("kernel_main")).bind("function"), &checker);
    const std::unique_ptr<clang::tooling::FrontendActionFactory> factory{
        clang::tooling::newFrontendActionFactory(&finder)};
    return clang::tooling::runToolOnCodeWithArgs(
        factory->create(),
        "#include \"" + std::string{kApiHeader} + "\"\n" + std::string{kernel},
        {"-std=c++20"},
        kKernelFile,
        "init-operation-pairing-test",
        std::make_shared<clang::PCHContainerOperations>(),
        {{std::string{kApiHeader}, std::string{kApiSource}}});
}

TEST(InitializationCheckerTest, LowersInitializerEffectsAndOperationGuardsInCallOrder) {
    LoweringManager manager;
    ASSERT_TRUE(Lower(manager, "void kernel_main() { add_init(0, 1); mul_init(0, 1); add_tiles(0, 1); }"));
    const Program& program{manager.program()};
    const FactSpace& space{manager.fact_space()};
    EXPECT_EQ(llvm::toString(VerifyProgram(program, space)), "");
    ASSERT_EQ(manager.roots().size(), 1U);
    const Procedure& root{program.procedures.at(manager.roots().front())};
    const auto block{
        std::find_if(root.blocks.begin(), root.blocks.end(), [](const Block& item) { return !item.nodes.empty(); })};
    ASSERT_NE(block, root.blocks.end());
    ASSERT_EQ(block->nodes.size(), 3U);

    const auto* add_init{std::get_if<EventNode>(&block->nodes[0])};
    const auto* mul_init{std::get_if<EventNode>(&block->nodes[1])};
    const auto* add_tiles{std::get_if<EventNode>(&block->nodes[2])};
    ASSERT_NE(add_init, nullptr);
    ASSERT_NE(mul_init, nullptr);
    ASSERT_NE(add_tiles, nullptr);

    const EventSemantics& add{program.events.at(add_init->event)};
    const EventSemantics& mul{program.events.at(mul_init->event)};
    const EventSemantics& tiles{program.events.at(add_tiles->event)};
    EXPECT_EQ(add.name, "add_init");
    EXPECT_EQ(mul.name, "mul_init");
    EXPECT_EQ(tiles.name, "add_tiles");
    EXPECT_TRUE(add.guards.empty());
    EXPECT_TRUE(mul.guards.empty());
    ASSERT_EQ(tiles.guards.size(), 1U);
    const Guard& guard{tiles.guards.front()};
    EXPECT_EQ(space.state_name(guard.attribute, 0), "none");
    EXPECT_EQ(Apply(add.effect, space.Full()), guard.accepted);
    const FactSet after_mul{Apply(mul.effect, guard.accepted)};
    const std::vector<StateId> states{space.States(after_mul, guard.attribute)};
    ASSERT_EQ(states.size(), 1U);
    EXPECT_EQ(space.state_name(guard.attribute, states.front()), "mul_init");
    EXPECT_EQ(tiles.effect, Identity(space));
    EXPECT_TRUE(program.anchors.at(add_tiles->site).starts_with(kKernelFile));
}

TEST(InitializationCheckerTest, PreservesBranchPredecessors) {
    LoweringManager manager;
    ASSERT_TRUE(Lower(manager, "void kernel_main() { if (flag) { add_init(0, 1); } add_tiles(0, 1); }"));
    const Program& program{manager.program()};
    EXPECT_EQ(llvm::toString(VerifyProgram(program, manager.fact_space())), "");
    const Procedure& root{program.procedures.at(manager.roots().front())};
    const auto operation{std::find_if(root.blocks.begin(), root.blocks.end(), [&program](const Block& block) {
        return std::any_of(block.nodes.begin(), block.nodes.end(), [&program](const Node& node) {
            const auto* event{std::get_if<EventNode>(&node)};
            return event != nullptr && program.events.at(event->event).name == "add_tiles";
        });
    })};
    ASSERT_NE(operation, root.blocks.end());
    EXPECT_EQ(operation->predecessors.size(), 2U);
}

TEST(InitializationCheckerTest, SharesEventsAndKeepsCallsWithinEachContext) {
    LoweringManager manager;
    const std::string_view kernel{"void setup() { copy_tile_init(0); } void kernel_main() { setup(); copy_tile(0); }"};
    ASSERT_TRUE(Lower(manager, kernel));
    const Program& program{manager.program()};
    const std::size_t event_count{program.events.size()};
    ASSERT_TRUE(Lower(manager, kernel));
    EXPECT_EQ(llvm::toString(VerifyProgram(program, manager.fact_space())), "");
    EXPECT_EQ(program.events.size(), event_count);
    ASSERT_EQ(manager.roots().size(), 2U);
    EXPECT_NE(manager.roots()[0], manager.roots()[1]);

    std::vector<ProcedureId> helpers;
    for (const ProcedureId root_id : manager.roots()) {
        const Procedure& root{program.procedures.at(root_id)};
        const auto root_block{std::find_if(
            root.blocks.begin(), root.blocks.end(), [](const Block& block) { return !block.nodes.empty(); })};
        ASSERT_NE(root_block, root.blocks.end());
        const auto* setup{std::get_if<CallNode>(&root_block->nodes.front())};
        ASSERT_NE(setup, nullptr);
        helpers.push_back(setup->callee);
        const Procedure& helper{program.procedures.at(setup->callee)};
        EXPECT_EQ(helper.name, "setup");
        EXPECT_FALSE(helper.is_implementation);
        const auto helper_block{std::find_if(
            helper.blocks.begin(), helper.blocks.end(), [](const Block& block) { return !block.nodes.empty(); })};
        ASSERT_NE(helper_block, helper.blocks.end());
        const auto* copy_tile_init{std::get_if<CallNode>(&helper_block->nodes.front())};
        ASSERT_NE(copy_tile_init, nullptr);
        const Procedure& implementation{program.procedures.at(copy_tile_init->callee)};
        EXPECT_EQ(implementation.name, "copy_tile_init");
        EXPECT_TRUE(implementation.is_implementation);
    }
    EXPECT_NE(helpers[0], helpers[1]);
}

TEST(InitializationCheckerTest, KeepsRecursiveCallsAndSkipsUnavailableDefinitions) {
    LoweringManager manager;
    ASSERT_TRUE(Lower(
        manager,
        "void external(); namespace user { void add_tiles(int, int) { if (flag) add_tiles(0, 1); } } "
        "void kernel_main() { external(); user::add_tiles(0, 1); }"));
    const Program& program{manager.program()};
    EXPECT_EQ(llvm::toString(VerifyProgram(program, manager.fact_space())), "");
    ASSERT_EQ(program.procedures.size(), 2U);
    const Procedure& root{program.procedures.at(manager.roots().front())};
    const auto block{
        std::find_if(root.blocks.begin(), root.blocks.end(), [](const Block& item) { return !item.nodes.empty(); })};
    ASSERT_NE(block, root.blocks.end());
    ASSERT_EQ(block->nodes.size(), 1U);
    const auto* call{std::get_if<CallNode>(&block->nodes.front())};
    ASSERT_NE(call, nullptr);
    const Procedure& helper{program.procedures.at(call->callee)};
    const auto recursive_block{std::find_if(
        helper.blocks.begin(), helper.blocks.end(), [](const Block& item) { return !item.nodes.empty(); })};
    ASSERT_NE(recursive_block, helper.blocks.end());
    const auto* recursive_call{std::get_if<CallNode>(&recursive_block->nodes.front())};
    ASSERT_NE(recursive_call, nullptr);
    EXPECT_EQ(recursive_call->callee, call->callee);
}

}  // namespace
}  // namespace tt::lint
