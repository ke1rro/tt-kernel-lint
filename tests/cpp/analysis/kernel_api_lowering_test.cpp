#include "ttkl/analysis/kernel_api_lowering.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "llvm/Support/Error.h"

#include "ttkl/analysis/program.hpp"
#include "ttkl/analysis/solver.hpp"
#include "ttkl/analysis/transfer_function.hpp"
#include "ttkl/kernel_api/common.hpp"
#include "ttkl/kernel_api/rule.hpp"
#include "ttkl/kernel_api/rules_db.hpp"

#include "program_builder.hpp"

namespace tt::lint::test {
namespace {

class KernelApiLoweringTest : public ::testing::Test {
protected:
    ApiFactSchema schema_{llvm::cantFail(ApiFactSchema::Build())};
    ProgramBuilder builder_;
    EventTranslator translator_{schema_, builder_.program()};

    [[nodiscard]] EventId Event(const std::string_view name) {
        const std::optional<EventId> id{llvm::cantFail(translator_.TryGetOrAddEvent(name))};
        EXPECT_TRUE(id.has_value()) << name;
        return id.value_or(0);
    }

    AnchorId Emit(const ProcedureId procedure, const BlockId block, const std::string_view name, std::string anchor) {
        return builder_.AddEventNode(procedure, block, Event(name), std::move(anchor));
    }

    [[nodiscard]] Solution SolveKernel(const ProcedureId root) {
        const AnchorId exit_site{builder_.AddAnchor("kernel.cpp:exit")};
        llvm::Expected<Solution> solution{
            Solve(builder_.program(), schema_.space(), schema_.MakeSolveOptions(root, exit_site))};
        if (!solution) {
            ADD_FAILURE() << llvm::toString(solution.takeError());
            return {};
        }
        return std::move(*solution);
    }
};

TEST_F(KernelApiLoweringTest, BuildsCompactFactSpaceForExusAndSingletonResources) {
    // 8 EXUs (320 bits) + 3 singleton resources (dst_math, dst_pack, dest_acc = 6 bits).
    EXPECT_EQ(schema_.space().attribute_count(), 11U);
    EXPECT_EQ(schema_.space().size(), 326U);

    for (std::size_t index{0}; index < kExuUnitCount; ++index) {
        const auto unit{static_cast<ExuUnit>(index)};
        const std::optional<AttributeId> attribute{schema_.ExuAttribute(unit)};
        ASSERT_TRUE(attribute.has_value()) << ToString(unit);
        EXPECT_EQ(schema_.TargetOf(*attribute), AttributeTarget{unit});
    }

    EXPECT_TRUE(schema_.ResourceAttribute(ResourceKind::kDstMath).has_value());
    EXPECT_TRUE(schema_.ResourceAttribute(ResourceKind::kDstPack).has_value());
    EXPECT_TRUE(schema_.ResourceAttribute(ResourceKind::kDestAcc).has_value());
    // Per-key resources are deferred until argument/interval tracking is added.
    EXPECT_FALSE(schema_.ResourceAttribute(ResourceKind::kCbIn).has_value());
    EXPECT_FALSE(schema_.ResourceAttribute(ResourceKind::kCbOut).has_value());
    EXPECT_FALSE(schema_.ResourceAttribute(ResourceKind::kNocRd).has_value());
    EXPECT_FALSE(schema_.ResourceAttribute(ResourceKind::kNocWr).has_value());
    EXPECT_FALSE(schema_.ResourceAttribute(ResourceKind::kNocAtomic).has_value());
}

TEST(ApiFactSchemaValidationTest, RejectsEmptyThreadMask) {
    llvm::Expected<ApiFactSchema> empty{ApiFactSchema::Build(ThreadKind::kNone)};
    EXPECT_FALSE(static_cast<bool>(empty));
    llvm::consumeError(empty.takeError());
}

TEST_F(KernelApiLoweringTest, LowersAllInstructionsAndPassesVerifyProgram) {
    const ProcedureId kernel{builder_.AddProcedure("all_ops", 1)};
    for (std::size_t index{0}; index < kInstructionCount; ++index) {
        const auto id{static_cast<InstructionId>(index)};
        const EventId event_id{llvm::cantFail(translator_.GetOrAddEvent(id))};
        EXPECT_EQ(translator_.InstructionIdFor(event_id), id);
        EXPECT_EQ(translator_.InstructionFor(event_id), &InstructionAt(id));
        builder_.AddEventNode(kernel, 0, event_id, std::string{InstructionAt(id).name});
    }
    EXPECT_EQ(builder_.program().events.size(), kInstructionCount);
    llvm::Error error{VerifyProgram(builder_.program(), schema_.space())};
    EXPECT_FALSE(static_cast<bool>(error)) << llvm::toString(std::move(error));
}

TEST_F(KernelApiLoweringTest, SkipsTautologicalGuards) {
    const Instruction* const reconfig{FindInstruction("pack_reconfig_data_format")};
    ASSERT_NE(reconfig, nullptr);
    const EventSemantics lowered{llvm::cantFail(schema_.LowerInstruction(*reconfig))};
    EXPECT_TRUE(lowered.guards.empty());
}

TEST_F(KernelApiLoweringTest, CachesTranslatedEventsAndHandlesUnknownAndPreexistingEvents) {
    const EventId manual{builder_.AddEvent(EventSemantics{Identity(schema_.space()), "manual", {}})};
    EventTranslator fresh{schema_, builder_.program()};
    EXPECT_EQ(fresh.InstructionFor(manual), nullptr);
    EXPECT_EQ(fresh.InstructionIdFor(manual), std::nullopt);

    const std::optional<EventId> unknown{llvm::cantFail(fresh.TryGetOrAddEvent("not_a_tt_metal_api"))};
    EXPECT_FALSE(unknown.has_value());

    const std::optional<EventId> first{llvm::cantFail(fresh.TryGetOrAddEvent("add_init"))};
    const std::optional<EventId> second{llvm::cantFail(fresh.TryGetOrAddEvent("add_init"))};
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(first, second);
    EXPECT_EQ(builder_.program().events.size(), 2U);
    ASSERT_NE(fresh.InstructionFor(*first), nullptr);
    EXPECT_EQ(fresh.InstructionFor(*first)->name, "add_init");

    llvm::Expected<EventId> oob{fresh.GetOrAddEvent(static_cast<InstructionId>(kInstructionCount))};
    EXPECT_FALSE(static_cast<bool>(oob));
    llvm::consumeError(oob.takeError());
}

TEST_F(KernelApiLoweringTest, AcceptsValidFpuAndSfpuCoexistenceKernel) {
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 1)};
    Emit(kernel, 0, "compute_kernel_hw_startup", "kernel.cpp:1");
    Emit(kernel, 0, "add_init", "kernel.cpp:2");
    Emit(kernel, 0, "exp_tile_init", "kernel.cpp:3");
    Emit(kernel, 0, "cb_wait_front", "kernel.cpp:4");
    Emit(kernel, 0, "cb_wait_front", "kernel.cpp:5");
    Emit(kernel, 0, "tile_regs_acquire", "kernel.cpp:6");
    Emit(kernel, 0, "add_tiles", "kernel.cpp:7");
    Emit(kernel, 0, "exp_tile", "kernel.cpp:8");
    Emit(kernel, 0, "tile_regs_commit", "kernel.cpp:9");
    Emit(kernel, 0, "tile_regs_wait", "kernel.cpp:10");
    Emit(kernel, 0, "pack_tile", "kernel.cpp:11");
    Emit(kernel, 0, "cb_pop_front", "kernel.cpp:12");
    Emit(kernel, 0, "cb_pop_front", "kernel.cpp:13");
    Emit(kernel, 0, "tile_regs_release", "kernel.cpp:14");

    EXPECT_TRUE(SolveKernel(kernel).findings.empty());
}

TEST_F(KernelApiLoweringTest, AcceptsReducePackReinitAndUninitSequence) {
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 1)};
    Emit(kernel, 0, "compute_kernel_hw_startup", "kernel.cpp:1");
    Emit(kernel, 0, "reduce_init", "kernel.cpp:2");
    // Re-initializing the same dirty reduce mode is allowed by `require: [clean, reduce]`.
    Emit(kernel, 0, "reduce_init", "kernel.cpp:3");
    Emit(kernel, 0, "tile_regs_acquire", "kernel.cpp:4");
    Emit(kernel, 0, "reduce_tile", "kernel.cpp:5");
    Emit(kernel, 0, "tile_regs_commit", "kernel.cpp:6");
    Emit(kernel, 0, "tile_regs_wait", "kernel.cpp:7");
    Emit(kernel, 0, "pack_tile", "kernel.cpp:8");
    Emit(kernel, 0, "tile_regs_release", "kernel.cpp:9");
    Emit(kernel, 0, "reduce_uninit", "kernel.cpp:10");
    Emit(kernel, 0, "add_init", "kernel.cpp:11");

    EXPECT_TRUE(SolveKernel(kernel).findings.empty());
}

TEST_F(KernelApiLoweringTest, DetectsMissingReduceUninitBeforeSwitchAndAtExit) {
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 1)};
    Emit(kernel, 0, "compute_kernel_hw_startup", "kernel.cpp:1");
    const AnchorId reduce_site{Emit(kernel, 0, "reduce_init", "kernel.cpp:2")};
    Emit(kernel, 0, "add_init", "kernel.cpp:3");

    const Solution solution{SolveKernel(kernel)};
    const EventId add_init_event{Event("add_init")};
    bool saw_unpack_violation{false};
    bool saw_fpu_violation{false};
    bool saw_pack_exit_violation{false};
    for (const Finding& finding : solution.findings) {
        EXPECT_EQ(finding.severity, Severity::kDefinite);
        EXPECT_EQ(finding.origins, std::vector<AnchorId>{reduce_site});
        if (finding.event == add_init_event && finding.attribute == *schema_.ExuAttribute(ExuUnit::kUnpack)) {
            saw_unpack_violation = true;
        }
        if (finding.event == add_init_event && finding.attribute == *schema_.ExuAttribute(ExuUnit::kFpu)) {
            saw_fpu_violation = true;
        }
        if (finding.event == kKernelExit && finding.attribute == *schema_.ExuAttribute(ExuUnit::kPack)) {
            saw_pack_exit_violation = true;
        }
    }
    EXPECT_TRUE(saw_unpack_violation);
    EXPECT_TRUE(saw_fpu_violation);
    EXPECT_TRUE(saw_pack_exit_violation);
}

TEST_F(KernelApiLoweringTest, DetectsClobberedInitWithExactOrigin) {
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 1)};
    Emit(kernel, 0, "compute_kernel_hw_startup", "kernel.cpp:1");
    Emit(kernel, 0, "add_init", "kernel.cpp:2");
    const AnchorId mul_site{Emit(kernel, 0, "mul_init", "kernel.cpp:3")};
    Emit(kernel, 0, "tile_regs_acquire", "kernel.cpp:4");
    Emit(kernel, 0, "add_tiles", "kernel.cpp:5");
    Emit(kernel, 0, "tile_regs_commit", "kernel.cpp:6");

    const Solution solution{SolveKernel(kernel)};
    ASSERT_EQ(solution.findings.size(), 2U);  // unpack and fpu
    for (const Finding& finding : solution.findings) {
        EXPECT_EQ(finding.severity, Severity::kDefinite);
        EXPECT_EQ(finding.event, Event("add_tiles"));
        EXPECT_EQ(finding.origins, std::vector<AnchorId>{mul_site});
    }
}

TEST_F(KernelApiLoweringTest, DetectsPossibleViolationAcrossBranch) {
    // if (cond) add_init(); add_tiles();
    const ProcedureId kernel{builder_.AddProcedure("branch_kernel", 4)};
    builder_.AddEdge(kernel, 0, 1);
    builder_.AddEdge(kernel, 1, 2);
    builder_.AddEdge(kernel, 0, 2);
    builder_.AddEdge(kernel, 2, 3);
    const AnchorId startup_site{Emit(kernel, 0, "compute_kernel_hw_startup", "kernel.cpp:1")};
    Emit(kernel, 1, "add_init", "kernel.cpp:2");
    Emit(kernel, 2, "tile_regs_acquire", "kernel.cpp:3");
    Emit(kernel, 2, "add_tiles", "kernel.cpp:4");
    Emit(kernel, 2, "tile_regs_commit", "kernel.cpp:5");

    const Solution solution{SolveKernel(kernel)};
    ASSERT_EQ(solution.findings.size(), 2U);
    for (const Finding& finding : solution.findings) {
        EXPECT_EQ(finding.severity, Severity::kPossible);
        EXPECT_EQ(finding.origins, std::vector<AnchorId>{startup_site});
    }
}

TEST_F(KernelApiLoweringTest, DetectsPossibleViolationInLoop) {
    // startup(); loop { acquire; add_tiles; commit; add_init; }
    const ProcedureId kernel{builder_.AddProcedure("loop_kernel", 3)};
    builder_.AddEdge(kernel, 0, 1);
    builder_.AddEdge(kernel, 1, 1);
    builder_.AddEdge(kernel, 1, 2);
    const AnchorId startup_site{Emit(kernel, 0, "compute_kernel_hw_startup", "loop.cpp:1")};
    Emit(kernel, 1, "tile_regs_acquire", "loop.cpp:2");
    Emit(kernel, 1, "add_tiles", "loop.cpp:3");
    Emit(kernel, 1, "tile_regs_commit", "loop.cpp:4");
    Emit(kernel, 1, "add_init", "loop.cpp:5");

    const Solution solution{SolveKernel(kernel)};
    ASSERT_EQ(solution.findings.size(), 2U);
    for (const Finding& finding : solution.findings) {
        EXPECT_EQ(finding.severity, Severity::kPossible);
        EXPECT_EQ(finding.event, Event("add_tiles"));
        EXPECT_EQ(finding.origins, std::vector<AnchorId>{startup_site});
    }
}

TEST_F(KernelApiLoweringTest, DetectsDirtyExuLeakedFromHelper) {
    const ProcedureId helper{builder_.AddProcedure("init_reduce_helper", 1)};
    const AnchorId reduce_site{Emit(helper, 0, "reduce_init", "helper.hpp:10")};
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 1)};
    Emit(kernel, 0, "compute_kernel_hw_startup", "kernel.cpp:1");
    builder_.AddCall(kernel, 0, helper, "kernel.cpp:2");

    const Solution solution{SolveKernel(kernel)};
    ASSERT_EQ(solution.findings.size(), 3U);  // unpack, fpu, pack
    for (const Finding& finding : solution.findings) {
        EXPECT_EQ(finding.event, kKernelExit);
        EXPECT_EQ(finding.severity, Severity::kDefinite);
        EXPECT_EQ(finding.origins, std::vector<AnchorId>{reduce_site});
    }
}

TEST_F(KernelApiLoweringTest, RejectsPackTileUnderPackUntilizeAndAfterCleanup) {
    const ProcedureId untilize_kernel{builder_.AddProcedure("untilize_bad", 1)};
    Emit(untilize_kernel, 0, "compute_kernel_hw_startup", "k.cpp:1");
    const AnchorId init_site{Emit(untilize_kernel, 0, "pack_untilize_dest_init", "k.cpp:2")};
    Emit(untilize_kernel, 0, "tile_regs_wait", "k.cpp:3");
    Emit(untilize_kernel, 0, "pack_tile", "k.cpp:4");
    Emit(untilize_kernel, 0, "tile_regs_release", "k.cpp:5");
    Emit(untilize_kernel, 0, "pack_untilize_uninit", "k.cpp:6");

    const Solution bad_untilize{SolveKernel(untilize_kernel)};
    ASSERT_EQ(bad_untilize.findings.size(), 1U);
    EXPECT_EQ(bad_untilize.findings[0].severity, Severity::kDefinite);
    EXPECT_EQ(bad_untilize.findings[0].event, Event("pack_tile"));
    EXPECT_EQ(bad_untilize.findings[0].origins, std::vector<AnchorId>{init_site});

    // After compute_kernel_hw_cleanup, pack is poisoned to uninit -> pack_tile fails until pack_init.
    const ProcedureId cleanup_bad{builder_.AddProcedure("cleanup_bad", 1)};
    Emit(cleanup_bad, 0, "compute_kernel_hw_startup", "c.cpp:1");
    const AnchorId cleanup_site{Emit(cleanup_bad, 0, "compute_kernel_hw_cleanup", "c.cpp:2")};
    Emit(cleanup_bad, 0, "tile_regs_wait", "c.cpp:3");
    Emit(cleanup_bad, 0, "pack_tile", "c.cpp:4");
    Emit(cleanup_bad, 0, "tile_regs_release", "c.cpp:5");

    const Solution bad_cleanup{SolveKernel(cleanup_bad)};
    ASSERT_EQ(bad_cleanup.findings.size(), 1U);
    EXPECT_EQ(bad_cleanup.findings[0].severity, Severity::kDefinite);
    EXPECT_EQ(bad_cleanup.findings[0].origins, std::vector<AnchorId>{cleanup_site});

    // Exiting right after cleanup is valid (uninit is not dirty), and pack_init restores pack_tile.
    const ProcedureId cleanup_ok{builder_.AddProcedure("cleanup_ok", 1)};
    Emit(cleanup_ok, 0, "compute_kernel_hw_startup", "ok.cpp:1");
    Emit(cleanup_ok, 0, "compute_kernel_hw_cleanup", "ok.cpp:2");
    EXPECT_TRUE(SolveKernel(cleanup_ok).findings.empty());
    Emit(cleanup_ok, 0, "pack_init", "ok.cpp:3");
    Emit(cleanup_ok, 0, "tile_regs_wait", "ok.cpp:4");
    Emit(cleanup_ok, 0, "pack_tile", "ok.cpp:5");
    Emit(cleanup_ok, 0, "tile_regs_release", "ok.cpp:6");
    EXPECT_TRUE(SolveKernel(cleanup_ok).findings.empty());
}

TEST_F(KernelApiLoweringTest, DetectsTilizeBlockDeadlockInsideDstAcquire) {
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 1)};
    Emit(kernel, 0, "compute_kernel_hw_startup", "k.cpp:1");
    Emit(kernel, 0, "tilize_init", "k.cpp:2");
    const AnchorId acquire_site{Emit(kernel, 0, "tile_regs_acquire", "k.cpp:3")};
    Emit(kernel, 0, "tilize_block", "k.cpp:4");
    Emit(kernel, 0, "tile_regs_commit", "k.cpp:5");
    Emit(kernel, 0, "tilize_uninit", "k.cpp:6");

    const Solution solution{SolveKernel(kernel)};
    ASSERT_EQ(solution.findings.size(), 1U);
    EXPECT_EQ(solution.findings[0].severity, Severity::kDefinite);
    EXPECT_EQ(solution.findings[0].event, Event("tilize_block"));
    EXPECT_EQ(solution.findings[0].attribute, *schema_.ResourceAttribute(ResourceKind::kDstMath));
    EXPECT_EQ(solution.findings[0].origins, std::vector<AnchorId>{acquire_site});
}

TEST_F(KernelApiLoweringTest, DetectsDirtyOpMulReduceScalarAndDestAccLeak) {
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 1)};
    Emit(kernel, 0, "compute_kernel_hw_startup", "k.cpp:1");
    const AnchorId acc_site{Emit(kernel, 0, "enable_fp32_dest_acc", "k.cpp:2")};
    Emit(kernel, 0, "mul_reduce_scalar_init", "k.cpp:3");
    Emit(kernel, 0, "tile_regs_acquire", "k.cpp:4");
    const AnchorId mrs_site{Emit(kernel, 0, "mul_reduce_scalar_tile", "k.cpp:5")};
    Emit(kernel, 0, "tile_regs_commit", "k.cpp:6");
    Emit(kernel, 0, "tile_regs_wait", "k.cpp:7");
    Emit(kernel, 0, "pack_tile", "k.cpp:8");
    Emit(kernel, 0, "tile_regs_release", "k.cpp:9");

    const Solution leaked{SolveKernel(kernel)};
    ASSERT_EQ(leaked.findings.size(), 2U);
    bool saw_pack_dirty{false};
    bool saw_dest_acc{false};
    for (const Finding& finding : leaked.findings) {
        EXPECT_EQ(finding.event, kKernelExit);
        EXPECT_EQ(finding.severity, Severity::kDefinite);
        if (finding.attribute == *schema_.ExuAttribute(ExuUnit::kPack)) {
            saw_pack_dirty = finding.origins == std::vector<AnchorId>{mrs_site};
        }
        if (finding.attribute == *schema_.ResourceAttribute(ResourceKind::kDestAcc)) {
            saw_dest_acc = finding.origins == std::vector<AnchorId>{acc_site};
        }
    }
    EXPECT_TRUE(saw_pack_dirty);
    EXPECT_TRUE(saw_dest_acc);

    Emit(kernel, 0, "mul_reduce_scalar_uninit", "k.cpp:10");
    Emit(kernel, 0, "disable_fp32_dest_acc", "k.cpp:11");
    EXPECT_TRUE(SolveKernel(kernel).findings.empty());
}

TEST(ApiFactSchemaThreadFilterTest, FiltersAttributesAndInstructionsByThread) {
    const ApiFactSchema math_schema{llvm::cantFail(ApiFactSchema::Build(ThreadKind::kMath))};
    EXPECT_EQ(math_schema.space().attribute_count(), 4U);  // fpu, sfpu, dst_math, dest_acc
    EXPECT_TRUE(math_schema.ExuAttribute(ExuUnit::kFpu).has_value());
    EXPECT_TRUE(math_schema.ExuAttribute(ExuUnit::kSfpu).has_value());
    EXPECT_FALSE(math_schema.ExuAttribute(ExuUnit::kUnpack).has_value());
    EXPECT_FALSE(math_schema.ExuAttribute(ExuUnit::kPack).has_value());
    EXPECT_TRUE(math_schema.ResourceAttribute(ResourceKind::kDstMath).has_value());
    EXPECT_FALSE(math_schema.ResourceAttribute(ResourceKind::kDstPack).has_value());

    const EventSemantics pack_on_math{llvm::cantFail(math_schema.LowerInstruction(*FindInstruction("pack_tile")))};
    EXPECT_TRUE(pack_on_math.guards.empty());
    EXPECT_EQ(pack_on_math.effect, Identity(math_schema.space()));

    // tile_regs_acquire_math_clear touches dst_math, but runs only on math, so it is a no-op on unpack.
    const ApiFactSchema unpack_schema{llvm::cantFail(ApiFactSchema::Build(ThreadKind::kUnpack))};
    const EventSemantics math_clear_on_unpack{
        llvm::cantFail(unpack_schema.LowerInstruction(*FindInstruction("tile_regs_acquire_math_clear")))};
    EXPECT_TRUE(math_clear_on_unpack.guards.empty());
    EXPECT_EQ(math_clear_on_unpack.effect, Identity(unpack_schema.space()));
}

TEST(ApiFactSchemaThreadFilterTest, TracksDataflowPcieStateOnDmSchema) {
    const ApiFactSchema dm_schema{llvm::cantFail(ApiFactSchema::Build(ThreadKind::kDm))};
    EXPECT_EQ(dm_schema.space().attribute_count(), 3U);  // noc_rd_state, noc_wr_state, noc_inline_state

    ProgramBuilder builder;
    EventTranslator translator{dm_schema, builder.program()};
    const ProcedureId kernel{builder.AddProcedure("reader_main", 1)};
    const AnchorId set_site{builder.AddEventNode(
        kernel, 0, *llvm::cantFail(translator.TryGetOrAddEvent("noc_async_read_set_pcie_state")), "dm.cpp:1")};
    builder.AddEventNode(
        kernel, 0, *llvm::cantFail(translator.TryGetOrAddEvent("noc_async_read_with_state")), "dm.cpp:2");
    const AnchorId exit_site{builder.AddAnchor("dm.cpp:exit")};

    const Solution leaked{
        llvm::cantFail(Solve(builder.program(), dm_schema.space(), dm_schema.MakeSolveOptions(kernel, exit_site)))};
    ASSERT_EQ(leaked.findings.size(), 1U);
    EXPECT_EQ(leaked.findings[0].event, kKernelExit);
    EXPECT_EQ(leaked.findings[0].severity, Severity::kDefinite);
    EXPECT_EQ(leaked.findings[0].origins, std::vector<AnchorId>{set_site});

    builder.AddEventNode(
        kernel, 0, *llvm::cantFail(translator.TryGetOrAddEvent("noc_async_read_clear_pcie_state")), "dm.cpp:3");
    const Solution clean{
        llvm::cantFail(Solve(builder.program(), dm_schema.space(), dm_schema.MakeSolveOptions(kernel, exit_site)))};
    EXPECT_TRUE(clean.findings.empty());
}

}  // namespace
}  // namespace tt::lint::test
