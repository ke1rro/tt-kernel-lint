#include "ttkl/check/checker.hpp"

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include <gtest/gtest.h>

#include "clang/Frontend/ASTUnit.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/analysis/kernel_api_lowering.hpp"
#include "ttkl/analysis/lowering_manager.hpp"
#include "ttkl/analysis/program.hpp"
#include "ttkl/analysis/solver.hpp"
#include "ttkl/compilation_ctx.hpp"
#include "ttkl/frontend.hpp"
#include "ttkl/sfpi_toolchain.hpp"

namespace tt::lint {
namespace {

constexpr std::string_view kApiSource{R"(#pragma once
namespace ckernel {
enum class EltwiseBinaryType { ELWMUL, ELWADD, ELWSUB, UNKNOWN };
template<bool full_init, EltwiseBinaryType op> void binary_tiles_init() {}
inline void compute_kernel_hw_startup() {}
inline void add_init() {}
inline void mul_init() {}
inline void add_tiles() {}
inline void mul_tiles() {}
inline void matmul_block_init() {}
inline void matmul_tiles() {}
inline void tilize_init() {}
inline void tilize_uninit() {}
inline void tile_regs_acquire() {}
inline void tile_regs_commit() {}
inline void copy_init() {}
inline void copy_tile() {}
inline void copy_tile_init() { copy_init(); }
inline void copy_and_hold() { copy_tile(); }
}
using namespace ckernel;
volatile bool flag;
)"};

llvm::Expected<KernelAnalysis> Check(const ApiFactSchema& schema, std::string_view source, bool enabled = false) {
    const CompileCommand command{
        "/",
        "/virtual/trisck.cc",
        {"clang++", "-std=c++20", "-fsyntax-only", enabled ? "-DENABLED=1" : "-DENABLED=0", "/virtual/trisck.cc"}};
    const std::array<FileOverlay, 3> files{
        {{command.source_file, "#include \"tt_metal/hw/inc/api/compute/api.h\"\n#include \"kernel.cpp\"\n"},
         {"/virtual/tt_metal/hw/inc/api/compute/api.h", std::string{kApiSource}},
         {"/virtual/kernel.cpp", std::string{source}}}};
    auto ast{BuildAst(command, files)};
    if (!ast) {
        return ast.takeError();
    }
    return AnalyzeKernel((*ast)->getASTContext(), schema);
}

class InitializationCheckerTest : public ::testing::Test {
protected:
    LoweringManager lowering_;
    const ApiFactSchema& math_{llvm::cantFail(lowering_.SchemaFor(ThreadRole::kMath))};

    KernelAnalysis Analyze(std::string_view source) const {
        auto result{Check(math_, source)};
        if (!result) {
            ADD_FAILURE() << llvm::toString(result.takeError());
            return {};
        }
        return std::move(*result);
    }
};

TEST_F(InitializationCheckerTest, LowersCallsInOrderAndReportsTheOverwritingInitializer) {
    const auto analysis{Analyze(R"(void kernel_main() {
        compute_kernel_hw_startup();
        tile_regs_acquire();
        add_init();
        mul_init();
        add_tiles();
        tile_regs_commit();
    })")};
    const auto& program{analysis.program};
    ASSERT_EQ(program.procedures.size(), 1U);
    const auto& blocks{program.procedures.front().blocks};
    const auto block{std::ranges::find_if(blocks, [](const Block& item) { return !item.nodes.empty(); })};
    ASSERT_NE(block, blocks.end());
    ASSERT_EQ(block->nodes.size(), 6U);
    const auto& add{program.events.at(std::get<EventNode>(block->nodes[2]).event)};
    const auto& mul{program.events.at(std::get<EventNode>(block->nodes[3]).event)};
    const auto& tiles{program.events.at(std::get<EventNode>(block->nodes[4]).event)};
    EXPECT_EQ(add.name, "add_init");
    EXPECT_EQ(mul.name, "mul_init");
    EXPECT_EQ(tiles.name, "add_tiles");
    ASSERT_EQ(analysis.solution.findings.size(), 1U);
    const auto& finding{analysis.solution.findings.front()};
    EXPECT_EQ(finding.severity, Severity::kDefinite);
    EXPECT_EQ(math_.space().attribute_name(finding.attribute), "fpu");
    ASSERT_EQ(finding.origins.size(), 1U);
    EXPECT_TRUE(program.anchors.at(finding.origins.front()).starts_with("/virtual/kernel.cpp:5:"));
    EXPECT_TRUE(program.anchors.at(finding.sites.front().reported_site).starts_with("/virtual/kernel.cpp:6:"));
}

TEST_F(InitializationCheckerTest, PreservesBranchesAndLoopCarriedState) {
    for (const auto* source :
         {"void kernel_main(){compute_kernel_hw_startup(); tile_regs_acquire(); if(flag) add_init(); add_tiles(); "
          "tile_regs_commit();}",
          "void kernel_main(){compute_kernel_hw_startup(); tile_regs_acquire(); while(flag){add_tiles(); add_init();} "
          "tile_regs_commit();}"}) {
        const auto analysis{Analyze(source)};
        ASSERT_EQ(analysis.solution.findings.size(), 1U);
        const auto& finding{analysis.solution.findings.front()};
        EXPECT_EQ(finding.severity, Severity::kPossible);
        EXPECT_EQ(analysis.program.events.at(finding.event).name, "add_tiles");
        EXPECT_TRUE(std::ranges::any_of(analysis.program.procedures.front().blocks, [](const Block& block) {
            return block.predecessors.size() == 2;
        }));
    }
    EXPECT_TRUE(Analyze(R"(void kernel_main(){
        compute_kernel_hw_startup();
        while(flag){tile_regs_acquire(); add_init(); add_tiles(); mul_init(); mul_tiles(); tile_regs_commit();}
    })")
                    .solution.findings.empty());
}

TEST_F(InitializationCheckerTest, IsolatesVariantsAcrossFailuresAndFollowsTemplateHelpers) {
    constexpr std::string_view source{R"(
        template<bool Init> void setup() { if constexpr (Init) add_init(); else mul_init(); }
        void kernel_main() {
            compute_kernel_hw_startup();
            tile_regs_acquire();
            setup<ENABLED>();
            add_tiles();
            tile_regs_commit();
        })"};
    for (const bool enabled : {true, false, false, true}) {
        auto analysis{Check(math_, source, enabled)};
        ASSERT_TRUE(static_cast<bool>(analysis)) << llvm::toString(analysis.takeError());
        EXPECT_EQ(analysis->program.procedures.size(), 2U);
        EXPECT_EQ(analysis->program.events.size(), 5U);
        EXPECT_EQ(analysis->solution.findings.size(), enabled ? 0U : 1U);
        auto invalid{Check(math_, "void kernel_main(int) {}")};
        ASSERT_FALSE(static_cast<bool>(invalid));
        EXPECT_NE(llvm::toString(invalid.takeError()).find("missing"), std::string::npos);
    }
}

TEST_F(InitializationCheckerTest, SelectsTheWrapperCalleeAndRejectsAmbiguousOrMissingEntries) {
    const auto shim{Analyze(R"(
        namespace unused { void kernel_main(){add_tiles();} }
        void math_main(){add_tiles();}
        #define TT_KERNEL(name) void name(int)
        TT_KERNEL(compute){compute_kernel_hw_startup(); add_init();}
        void kernel_main(){compute(1);}
        unsigned run_kernel(){if constexpr (false) math_main(); else kernel_main(); return 0;}
    )")};
    ASSERT_EQ(shim.program.procedures.size(), 2U);
    EXPECT_EQ(shim.program.procedures[1].name, "compute");
    EXPECT_TRUE(shim.solution.findings.empty());
    const auto standalone{Analyze("#define MAIN math_main()\nvoid MAIN {}")};
    ASSERT_EQ(standalone.program.procedures.size(), 1U);
    EXPECT_EQ(standalone.program.procedures.front().name, "math_main");
    for (const auto* source :
         {"void kernel_main(){} void math_main(){}",
          "void kernel_main(){} void math_main(){} void run_kernel(){kernel_main(); math_main();}",
          "namespace unused { void kernel_main(){} } void pack_main(){}",
          "void kernel_main(){} void run_kernel(){}"}) {
        auto invalid{Check(math_, source)};
        ASSERT_FALSE(static_cast<bool>(invalid));
        EXPECT_FALSE(llvm::toString(invalid.takeError()).empty());
    }
}

TEST_F(InitializationCheckerTest, FollowsUnknownWrappersAndReportsTheKernelCall) {
    const auto analysis{Analyze(R"(void kernel_main() {
        compute_kernel_hw_startup();
        tile_regs_acquire();
        copy_and_hold();
        tile_regs_commit();
    })")};
    ASSERT_EQ(analysis.program.procedures.size(), 2U);
    EXPECT_TRUE(analysis.program.procedures[1].is_implementation);
    ASSERT_EQ(analysis.solution.findings.size(), 1U);
    const auto& site{analysis.solution.findings.front().sites.front()};
    EXPECT_TRUE(analysis.program.anchors.at(site.site).starts_with("/virtual/tt_metal/"));
    EXPECT_TRUE(analysis.program.anchors.at(site.reported_site).starts_with("/virtual/kernel.cpp:4:"));
    const auto valid{Analyze(R"(void kernel_main(){
        compute_kernel_hw_startup(); tile_regs_acquire(); copy_tile_init(); copy_and_hold(); tile_regs_commit();
    })")};
    EXPECT_TRUE(valid.solution.findings.empty());
    EXPECT_EQ(valid.program.procedures.size(), 2U);
}

TEST_F(InitializationCheckerTest, FollowsConstructorsAndKnownFunctionPointers) {
    constexpr std::string_view source{R"(
        void compute() { add_tiles(); }
        struct Calculate { Calculate() { auto fn = &compute; fn(); } };
        struct Batch { Calculate calculate; };
        void kernel_main() {
            compute_kernel_hw_startup();
            tile_regs_acquire();
            if constexpr (ENABLED) add_init();
            Batch batch;
            tile_regs_commit();
        })"};
    for (const bool enabled : {false, true}) {
        auto result{Check(math_, source, enabled)};
        ASSERT_TRUE(static_cast<bool>(result)) << llvm::toString(result.takeError());
        ASSERT_EQ(result->solution.findings.size(), enabled ? 0U : 1U);
        if (!enabled) {
            const auto& finding{result->solution.findings.front()};
            EXPECT_EQ(result->program.events.at(finding.event).name, "add_tiles");
            EXPECT_EQ(finding.severity, Severity::kDefinite);
        }
    }
}

TEST_F(InitializationCheckerTest, ReportsIncompleteAnalysisForMutableIndirectCalls) {
    auto result{Check(math_, R"(void kernel_main() {
        auto fn = &add_init;
        if (flag) fn = &mul_init;
        fn();
    })")};
    ASSERT_FALSE(static_cast<bool>(result));
    const std::string error{llvm::toString(result.takeError())};
    EXPECT_NE(error.find("/virtual/kernel.cpp:4:"), std::string::npos);
    EXPECT_NE(error.find("unresolved indirect call"), std::string::npos);
}

TEST_F(InitializationCheckerTest, KeepsRecursiveHelpersAndIgnoresUserFunctionsWithApiNames) {
    const auto analysis{Analyze(R"(
        void external();
        namespace user { void add_tiles(){if(flag) add_tiles();} }
        namespace ckernel { void sub_tiles(){} }
        void kernel_main(){external(); user::add_tiles(); ckernel::sub_tiles();}
    )")};
    EXPECT_TRUE(analysis.solution.findings.empty());
    EXPECT_TRUE(analysis.program.events.empty());
    ASSERT_EQ(analysis.program.procedures.size(), 3U);
    const auto& helper{analysis.program.procedures[1]};
    EXPECT_TRUE(std::ranges::any_of(helper.blocks, [](const Block& block) {
        return std::ranges::any_of(block.nodes, [](const Node& node) {
            const auto* call{std::get_if<CallNode>(&node)};
            return call && call->callee == 1;
        });
    }));
}

TEST(ComputeThreadTest, AppliesTheRoleAndSpecializationOncePerCall) {
    LoweringManager lowering;
    for (const auto role : {ThreadRole::kMath, ThreadRole::kUnpack, ThreadRole::kPack, ThreadRole::kMath}) {
        const auto& schema{llvm::cantFail(lowering.SchemaFor(role))};
        const auto valid{llvm::cantFail(Check(schema, R"(void kernel_main(){
            compute_kernel_hw_startup(); tile_regs_acquire();
            if constexpr (false) binary_tiles_init<true, EltwiseBinaryType::UNKNOWN>();
            matmul_block_init(); matmul_tiles();
            binary_tiles_init<true, EltwiseBinaryType::ELWADD>(); add_tiles();
            tile_regs_commit();
        })"))};
        EXPECT_TRUE(valid.solution.findings.empty());
        const auto missing{llvm::cantFail(Check(schema, R"(void kernel_main(){
            compute_kernel_hw_startup(); tile_regs_acquire(); add_tiles(); tile_regs_commit();
        })"))};
        EXPECT_EQ(missing.solution.findings.size(), role == ThreadRole::kPack ? 0U : 1U);
        const auto partial{llvm::cantFail(Check(schema, R"(void kernel_main(){
            compute_kernel_hw_startup(); tile_regs_acquire();
            binary_tiles_init<false, EltwiseBinaryType::ELWADD>(); add_tiles();
            binary_tiles_init<true, EltwiseBinaryType::ELWMUL>(); add_tiles();
            tile_regs_commit();
        })"))};
        EXPECT_EQ(partial.solution.findings.size(), role == ThreadRole::kPack ? 0U : 1U);
        auto unknown{Check(schema, R"(void kernel_main(){
            compute_kernel_hw_startup();
            binary_tiles_init<true, EltwiseBinaryType::UNKNOWN>();
        })")};
        if (role == ThreadRole::kMath) {
            ASSERT_FALSE(static_cast<bool>(unknown));
            EXPECT_NE(llvm::toString(unknown.takeError()).find("eltwise_binary_type"), std::string::npos);
        } else {
            ASSERT_TRUE(static_cast<bool>(unknown)) << llvm::toString(unknown.takeError());
            EXPECT_TRUE(unknown->solution.findings.empty());
        }
    }
}

TEST(ComputeThreadTest, FormatsExitAndOriginAfterDestroyingTheAst) {
    const KernelId kernel{"tilize", "v1", ThreadRole::kPack};
    LoweringManager lowering;
    const auto& schema{llvm::cantFail(lowering.SchemaFor(kernel.role))};
    const auto analysis{llvm::cantFail(Check(schema, R"(void kernel_main() {
    compute_kernel_hw_startup();
    tilize_init();
})"))};
    ASSERT_EQ(analysis.solution.findings.size(), 1U);
    ASSERT_EQ(analysis.solution.findings.front().event, kKernelExit);
    std::string text;
    llvm::raw_string_ostream output{text};
    ReportFindings(output, analysis, schema.space(), kernel);
    EXPECT_NE(
        text.find("/virtual/kernel.cpp:4:1: definite initializer violation: kernel exit (pack,"), std::string::npos);
    EXPECT_NE(text.find("tilize/v1 pack"), std::string::npos);
    EXPECT_NE(text.find("/virtual/kernel.cpp:3:5: note: origin"), std::string::npos);
}
}  // namespace
}  // namespace tt::lint
