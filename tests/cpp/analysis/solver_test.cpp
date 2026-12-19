#include "ttkl/analysis/solver.hpp"

#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "llvm/Support/Error.h"

#include "ttkl/analysis/program.hpp"

#include "mini_compute_spec.hpp"

namespace tt::lint::test {
namespace {

using StateList = std::vector<StateId>;

class SolverTest : public MiniComputeSpec {};

TEST_F(SolverTest, AcceptsAnOperationAfterItsInitializer) {
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 1)};
    builder_.AddEventNode(kernel, 0, add_init_, "kernel.cpp:1");
    builder_.AddEventNode(kernel, 0, add_tiles_, "kernel.cpp:2");

    const Solution solution{SolveOk(Options(kernel))};
    EXPECT_TRUE(solution.findings.empty());
    ASSERT_EQ(solution.sites.size(), 1U);
    EXPECT_EQ(States(solution.sites[0].facts, fpu_), StateList{kFpuAdd});
}

TEST_F(SolverTest, MissingInitializerIsDefinite) {
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 1)};
    const AnchorId site{builder_.AddEventNode(kernel, 0, add_tiles_, "kernel.cpp:1")};

    const Solution solution{SolveOk(Options(kernel))};
    ASSERT_EQ(solution.findings.size(), 1U);
    const Finding& finding{solution.findings[0]};
    EXPECT_EQ(finding.severity, Severity::kDefinite);
    EXPECT_EQ(finding.event, add_tiles_);
    EXPECT_EQ(finding.attribute, fpu_);
    EXPECT_EQ(States(finding.active_states, fpu_), StateList{kFpuNone});
    EXPECT_TRUE(finding.from_initial_state);
    EXPECT_TRUE(finding.origins.empty());
    ASSERT_EQ(finding.sites.size(), 1U);
    EXPECT_EQ(finding.sites[0].site, site);
}

TEST_F(SolverTest, InitializerOnOneBranchIsPossible) {
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 4)};
    builder_.AddEdge(kernel, 0, 1);
    builder_.AddEdge(kernel, 1, 2);
    builder_.AddEdge(kernel, 0, 2);
    builder_.AddEdge(kernel, 2, 3);
    builder_.AddEventNode(kernel, 1, add_init_, "kernel.cpp:2");
    builder_.AddEventNode(kernel, 2, add_tiles_, "kernel.cpp:3");

    const Solution solution{SolveOk(Options(kernel))};
    ASSERT_EQ(solution.findings.size(), 1U);
    const Finding& finding{solution.findings[0]};
    EXPECT_EQ(finding.severity, Severity::kPossible);
    EXPECT_EQ(States(finding.active_states, fpu_), (StateList{kFpuNone, kFpuAdd}));
    EXPECT_EQ(States(finding.rejected_states, fpu_), StateList{kFpuNone});
}

TEST_F(SolverTest, AnotherInitializerReplacesTheActiveOne) {
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 1)};
    builder_.AddEventNode(kernel, 0, add_init_, "kernel.cpp:1");
    const AnchorId mul_site{builder_.AddEventNode(kernel, 0, mul_init_, "kernel.cpp:2")};
    builder_.AddEventNode(kernel, 0, add_tiles_, "kernel.cpp:3");

    const Solution solution{SolveOk(Options(kernel))};
    ASSERT_EQ(solution.findings.size(), 1U);
    const Finding& finding{solution.findings[0]};
    EXPECT_EQ(finding.severity, Severity::kDefinite);
    EXPECT_EQ(States(finding.active_states, fpu_), StateList{kFpuMul});
    EXPECT_EQ(finding.origins, std::vector<AnchorId>{mul_site});
    EXPECT_FALSE(finding.from_initial_state);
}

TEST_F(SolverTest, InitializerAfterTheOperationInALoopIsPossible) {
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 3)};
    builder_.AddEdge(kernel, 0, 1);
    builder_.AddEdge(kernel, 1, 1);
    builder_.AddEdge(kernel, 1, 2);
    builder_.AddEventNode(kernel, 1, add_tiles_, "kernel.cpp:2");
    builder_.AddEventNode(kernel, 1, add_init_, "kernel.cpp:3");

    const Solution solution{SolveOk(Options(kernel))};
    ASSERT_EQ(solution.findings.size(), 1U);
    EXPECT_EQ(solution.findings[0].severity, Severity::kPossible);
    EXPECT_EQ(States(solution.findings[0].active_states, fpu_), (StateList{kFpuNone, kFpuAdd}));
}

TEST_F(SolverTest, IgnoresUnreachableBlocks) {
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 3)};
    builder_.AddEdge(kernel, 0, 2);
    builder_.AddEventNode(kernel, 1, add_tiles_, "kernel.cpp:5");

    const Solution solution{SolveOk(Options(kernel))};
    EXPECT_TRUE(solution.sites.empty());
    EXPECT_TRUE(solution.findings.empty());
}

TEST_F(SolverTest, UsesTheSummaryOfAHelper) {
    const ProcedureId helper{builder_.AddProcedure("setup", 1)};
    builder_.AddEventNode(helper, 0, add_init_, "kernel.cpp:1");
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 1)};
    builder_.AddCall(kernel, 0, helper, "kernel.cpp:4");
    builder_.AddEventNode(kernel, 0, add_tiles_, "kernel.cpp:5");

    EXPECT_TRUE(SolveOk(Options(kernel)).findings.empty());
}

TEST_F(SolverTest, JoinsTheCallingContextsOfAHelper) {
    const ProcedureId helper{builder_.AddProcedure("run", 1)};
    const AnchorId site{builder_.AddEventNode(helper, 0, add_tiles_, "kernel.cpp:1")};
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 1)};
    builder_.AddEventNode(kernel, 0, add_init_, "kernel.cpp:4");
    builder_.AddCall(kernel, 0, helper, "kernel.cpp:5");
    const AnchorId mul_site{builder_.AddEventNode(kernel, 0, mul_init_, "kernel.cpp:6")};
    builder_.AddCall(kernel, 0, helper, "kernel.cpp:7");

    const Solution solution{SolveOk(Options(kernel))};
    ASSERT_EQ(solution.findings.size(), 1U);
    const Finding& finding{solution.findings[0]};
    EXPECT_EQ(finding.severity, Severity::kPossible);
    EXPECT_EQ(States(finding.active_states, fpu_), (StateList{kFpuAdd, kFpuMul}));
    EXPECT_EQ(finding.origins, std::vector<AnchorId>{mul_site});
    ASSERT_EQ(finding.sites.size(), 1U);
    EXPECT_EQ(finding.sites[0].site, site);
}

TEST_F(SolverTest, SolvesRecursiveProcedures) {
    const ProcedureId recurse{builder_.AddProcedure("recurse", 3)};
    builder_.AddEdge(recurse, 0, 1);
    builder_.AddEdge(recurse, 1, 2);
    builder_.AddEdge(recurse, 0, 2);
    builder_.AddEventNode(recurse, 1, add_init_, "kernel.cpp:2");
    builder_.AddCall(recurse, 1, recurse, "kernel.cpp:3");
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 1)};
    builder_.AddCall(kernel, 0, recurse, "kernel.cpp:6");
    builder_.AddEventNode(kernel, 0, add_tiles_, "kernel.cpp:7");

    const Solution solution{SolveOk(Options(kernel))};
    ASSERT_EQ(solution.findings.size(), 1U);
    EXPECT_EQ(solution.findings[0].severity, Severity::kPossible);
    EXPECT_EQ(States(solution.findings[0].active_states, fpu_), (StateList{kFpuNone, kFpuAdd}));
}

TEST_F(SolverTest, ReportsImplementationSitesAtTheKernelCall) {
    const ProcedureId api{builder_.AddProcedure("copy_and_hold", 1, /*is_implementation=*/true)};
    const AnchorId api_site{builder_.AddEventNode(api, 0, add_tiles_, "api.h:10")};
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 1)};
    const AnchorId call_site{builder_.AddCall(kernel, 0, api, "kernel.cpp:3")};

    const Solution solution{SolveOk(Options(kernel))};
    ASSERT_EQ(solution.findings.size(), 1U);
    ASSERT_EQ(solution.findings[0].sites.size(), 1U);
    EXPECT_EQ(solution.findings[0].sites[0].site, api_site);
    EXPECT_EQ(solution.findings[0].sites[0].reported_site, call_site);
}

TEST_F(SolverTest, ChecksExitGuards) {
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 1)};
    const AnchorId acquire_site{builder_.AddEventNode(kernel, 0, acquire_, "kernel.cpp:1")};
    const AnchorId exit_site{builder_.AddAnchor("kernel.cpp:9")};
    SolveOptions options{Options(kernel)};
    options.exit_guards.push_back(Accept(dst_, {kDstFree}));
    options.exit_site = exit_site;

    const Solution leaked{SolveOk(options)};
    ASSERT_EQ(leaked.findings.size(), 1U);
    const Finding& finding{leaked.findings[0]};
    EXPECT_EQ(finding.event, kKernelExit);
    EXPECT_EQ(finding.severity, Severity::kDefinite);
    EXPECT_EQ(finding.origins, std::vector<AnchorId>{acquire_site});
    EXPECT_EQ(finding.sites[0].site, exit_site);

    builder_.AddEventNode(kernel, 0, commit_, "kernel.cpp:2");
    EXPECT_TRUE(SolveOk(options).findings.empty());
}

TEST_F(SolverTest, AKernelThatNeverReturnsHasNoExitFacts) {
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 3)};
    builder_.AddEdge(kernel, 0, 1);
    builder_.AddEdge(kernel, 1, 1);
    builder_.AddEventNode(kernel, 1, acquire_, "kernel.cpp:2");
    SolveOptions options{Options(kernel)};
    options.exit_guards.push_back(Accept(dst_, {kDstFree}));

    const Solution solution{SolveOk(options)};
    EXPECT_FALSE(solution.exit_facts.has_value());
    ASSERT_EQ(solution.findings.size(), 1U);
    EXPECT_EQ(solution.findings[0].event, acquire_);
    EXPECT_EQ(solution.findings[0].severity, Severity::kPossible);
}

TEST_F(SolverTest, RejectsMalformedPrograms) {
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 2)};
    builder_.AddEdge(kernel, 1, 0);
    llvm::Expected<Solution> solution{Solve(builder_.program(), space_, Options(kernel))};
    ASSERT_FALSE(static_cast<bool>(solution));
    EXPECT_NE(llvm::toString(solution.takeError()).find("exit block has a successor"), std::string::npos);
}

TEST_F(SolverTest, RejectsGuardsOnTheWrongAttribute) {
    Guard mixed{Accept(fpu_, {kFpuAdd})};
    mixed.accepted |= space_.Singleton(dst_, kDstHeld);
    builder_.AddEvent(EventSemantics{Identity(space_), "mixed", {mixed}});
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 1)};
    llvm::Expected<Solution> solution{Solve(builder_.program(), space_, Options(kernel))};
    ASSERT_FALSE(static_cast<bool>(solution));
    EXPECT_NE(llvm::toString(solution.takeError()).find("accepts states of other attributes"), std::string::npos);
}

TEST_F(SolverTest, RejectsInitialFactsWithoutAStateOfEveryAttribute) {
    const ProcedureId kernel{builder_.AddProcedure("kernel_main", 1)};
    const SolveOptions options{space_.Singleton(fpu_, kFpuNone), {}, kernel, 0};
    llvm::Expected<Solution> solution{Solve(builder_.program(), space_, options)};
    ASSERT_FALSE(static_cast<bool>(solution));
    EXPECT_NE(llvm::toString(solution.takeError()).find("no state of 'dst'"), std::string::npos);
}

}  // namespace
}  // namespace tt::lint::test
