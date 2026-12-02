#include <vector>

#include <gtest/gtest.h>

#include "ttkl/analysis/program.hpp"
#include "ttkl/analysis/solver.hpp"

#include "mini_compute_spec.hpp"

namespace tt::lint::test {
namespace {

using Anchors = std::vector<AnchorId>;

class OriginTest : public MiniComputeSpec {};

TEST_F(OriginTest, MergesSitesWithTheSameCause) {
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 1)};
    builder_.AddEventNode(kernel, 0, add_init_, "kernel.cpp:1");
    const AnchorId mul_site{builder_.AddEventNode(kernel, 0, mul_init_, "kernel.cpp:2")};
    const AnchorId first{builder_.AddEventNode(kernel, 0, add_tiles_, "kernel.cpp:3")};
    const AnchorId second{builder_.AddEventNode(kernel, 0, add_tiles_, "kernel.cpp:4")};

    const Solution solution{SolveOk(Options(kernel))};
    ASSERT_EQ(solution.findings.size(), 1U);
    const Finding& finding{solution.findings[0]};
    EXPECT_EQ(finding.origins, Anchors{mul_site});
    ASSERT_EQ(finding.sites.size(), 2U);
    EXPECT_EQ(finding.sites[0].site, first);
    EXPECT_EQ(finding.sites[1].site, second);
}

TEST_F(OriginTest, KeepsDifferentCausesApart) {
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 1)};
    const AnchorId first_mul{builder_.AddEventNode(kernel, 0, mul_init_, "kernel.cpp:1")};
    builder_.AddEventNode(kernel, 0, add_tiles_, "kernel.cpp:2");
    builder_.AddEventNode(kernel, 0, add_init_, "kernel.cpp:3");
    const AnchorId second_mul{builder_.AddEventNode(kernel, 0, mul_init_, "kernel.cpp:4")};
    builder_.AddEventNode(kernel, 0, add_tiles_, "kernel.cpp:5");

    const Solution solution{SolveOk(Options(kernel))};
    ASSERT_EQ(solution.findings.size(), 2U);
    EXPECT_EQ(solution.findings[0].origins, Anchors{first_mul});
    EXPECT_EQ(solution.findings[1].origins, Anchors{second_mul});
}

TEST_F(OriginTest, FindsTheSetterInsideAHelper) {
    const ProcedureId helper{builder_.AddProcedure("reconfigure", 1)};
    const AnchorId mul_site{builder_.AddEventNode(helper, 0, mul_init_, "kernel.cpp:1")};
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 1)};
    builder_.AddEventNode(kernel, 0, add_init_, "kernel.cpp:4");
    builder_.AddCall(kernel, 0, helper, "kernel.cpp:5");
    builder_.AddEventNode(kernel, 0, add_tiles_, "kernel.cpp:6");

    const Solution solution{SolveOk(Options(kernel))};
    ASSERT_EQ(solution.findings.size(), 1U);
    EXPECT_EQ(solution.findings[0].origins, Anchors{mul_site});
}

TEST_F(OriginTest, ReportsTheInitialStateAndSettersTogether) {
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 4)};
    builder_.AddEdge(kernel, 0, 1);
    builder_.AddEdge(kernel, 1, 2);
    builder_.AddEdge(kernel, 0, 2);
    builder_.AddEdge(kernel, 2, 3);
    const AnchorId mul_site{builder_.AddEventNode(kernel, 1, mul_init_, "kernel.cpp:2")};
    builder_.AddEventNode(kernel, 2, add_tiles_, "kernel.cpp:3");

    const Solution solution{SolveOk(Options(kernel))};
    ASSERT_EQ(solution.findings.size(), 1U);
    const Finding& finding{solution.findings[0]};
    EXPECT_EQ(finding.severity, Severity::kDefinite);
    EXPECT_EQ(finding.origins, Anchors{mul_site});
    EXPECT_TRUE(finding.from_initial_state);
}

TEST_F(OriginTest, AFilterDropsTheOriginsOfTheStatesItRemoves) {
    const EventId keep_none{
        builder_.AddEvent(EventSemantics{Filter(space_, fpu_, space_.Singleton(fpu_, kFpuNone)), "keep_none", {}})};
    const EventId needs_none_or_add{
        builder_.AddEvent(EventSemantics{Identity(space_), "needs_none_or_add", {Accept(fpu_, {kFpuNone, kFpuAdd})}})};
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 4)};
    builder_.AddEdge(kernel, 0, 1);
    builder_.AddEdge(kernel, 1, 2);
    builder_.AddEdge(kernel, 0, 2);
    builder_.AddEdge(kernel, 2, 3);
    builder_.AddEventNode(kernel, 0, keep_none, "kernel.cpp:1");
    const AnchorId mul_site{builder_.AddEventNode(kernel, 1, mul_init_, "kernel.cpp:2")};
    builder_.AddEventNode(kernel, 2, needs_none_or_add, "kernel.cpp:3");
    SolveOptions options{Options(kernel)};
    options.initial.set(space_.Bit(fpu_, kFpuMul));

    const Solution solution{SolveOk(options)};
    ASSERT_EQ(solution.findings.size(), 1U);
    const Finding& finding{solution.findings[0]};
    EXPECT_EQ(finding.severity, Severity::kPossible);
    EXPECT_EQ(finding.origins, Anchors{mul_site});
    EXPECT_FALSE(finding.from_initial_state);
}

}  // namespace
}  // namespace tt::lint::test
