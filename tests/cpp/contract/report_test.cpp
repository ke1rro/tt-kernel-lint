#include <string>

#include <gtest/gtest.h>
#include "llvm/Support/raw_ostream.h"

#include "ttkl/contract/report.hpp"

namespace tt::lint::contract {
namespace {

TEST(PrintText, AcceptsRelatedEventsWithoutAKernelFrame) {
    const std::vector<SourceFrame> library_only{
        {.function = "llk_math_matmul_init", .file = "/tt-metal/llk_math_matmul_api.h", .line = 40, .column = 5}};
    ThreadReport report;
    report.properties.at(static_cast<std::size_t>(Property::kConfiguration)) = Verdict::kViolation;
    report.findings.push_back(
        Finding{
            .id = "operation-parameter",
            .property = Property::kConfiguration,
            .verdict = Verdict::kViolation,
            .message = "the parameter differs",
            .stack = library_only,
            .kernel_frame = library_only.size(),
            .related = {{.message = "initialized here", .stack = library_only, .kernel_frame = library_only.size()}}});

    std::string text;
    llvm::raw_string_ostream stream{text};
    PrintText(report, stream);

    EXPECT_NE(text.find("error: the parameter differs [operation-parameter]"), std::string::npos) << text;
    EXPECT_NE(text.find("note: initialized here"), std::string::npos) << text;
}

ThreadReport ReportWith(const Finding& finding) {
    ThreadReport report;
    report.properties.at(static_cast<std::size_t>(finding.property)) = finding.verdict;
    report.findings.push_back(finding);
    return report;
}

std::string TextOf(const ThreadReport& report, const TextOptions& options = {}) {
    std::string text;
    llvm::raw_string_ostream stream{text};
    PrintText(report, stream, options);
    return text;
}

const Finding kWarning{
    .id = "shared-register-owner",
    .property = Property::kSharedRegisters,
    .verdict = Verdict::kViolation,
    .severity = Severity::kWarning,
    .category = Category::kUnverifiedValue,
    .reason = "the values may be equal",
    .message = "the constant is foreign"};

TEST(PrintText, CountsRemarksUnlessVerbose) {
    const Finding assertion{
        .id = "library-assertion",
        .property = Property::kAssertions,
        .verdict = Verdict::kConditional,
        .severity = Severity::kRemark,
        .message = "the library requires free space",
        .inputs = {"circular-buffers"}};
    const auto report{ReportWith(assertion)};

    const auto brief{TextOf(report)};
    EXPECT_EQ(brief.find("free space"), std::string::npos) << brief;
    EXPECT_NE(brief.find("1 checks are not decided, they depend on circular-buffers"), std::string::npos) << brief;

    const auto full{TextOf(report, {.verbose = true})};
    EXPECT_NE(full.find("remark: the library requires free space [library-assertion]"), std::string::npos) << full;
}

TEST(PrintText, ExplainsWhyAWarningMayBeHarmless) {
    const auto text{TextOf(ReportWith(kWarning))};
    EXPECT_NE(text.find("warning: the constant is foreign [shared-register-owner]"), std::string::npos) << text;
    EXPECT_NE(text.find("this may be harmless: the values may be equal"), std::string::npos) << text;
    EXPECT_NE(text.find("shared-registers: violation"), std::string::npos) << text;
}

TEST(PrintText, KeepsAPromotedWarningApartFromAnError) {
    auto report{ReportWith(kWarning)};
    auto error{kWarning};
    error.severity = Severity::kError;
    error.reason.clear();
    report.findings.push_back(error);
    TextOptions options;
    options.policy.warnings_as_errors = RuleFilter::All();
    const auto text{TextOf(report, options)};
    EXPECT_NE(text.find("is foreign [shared-register-owner]"), std::string::npos) << text;
    EXPECT_NE(text.find("is foreign [shared-register-owner,-warnings-as-errors]"), std::string::npos) << text;
}

TEST(PrintText, SaysThatTheFilterHidesFindings) {
    TextOptions options;
    options.policy.shown = llvm::cantFail(RuleFilter::Parse("-shared-*"));
    const auto text{TextOf(ReportWith(kWarning), options)};
    EXPECT_EQ(text.find("the constant is foreign"), std::string::npos) << text;
    EXPECT_NE(text.find("the list of checks hides 1 errors and warnings"), std::string::npos) << text;
    EXPECT_NE(text.find("violation"), std::string::npos) << text;
}

TEST(PrintJson, KeepsTheVerdictWhenThePolicyChangesTheSeverity) {
    DiagnosticPolicy policy;
    policy.warnings_as_errors = llvm::cantFail(RuleFilter::Parse("shared-*"));
    std::string text;
    llvm::raw_string_ostream stream{text};
    PrintJson(ReportWith(kWarning), stream, policy);
    EXPECT_NE(text.find(R"("severity":"error")"), std::string::npos) << text;
    EXPECT_NE(text.find(R"("category":"unverified-value")"), std::string::npos) << text;
    EXPECT_NE(text.find(R"("verdict":"violation")"), std::string::npos) << text;
}

TEST(RuleFilter, FollowsTheLastMatchingGlob) {
    const auto filter{llvm::cantFail(RuleFilter::Parse("window-*,-window-balance"))};
    EXPECT_TRUE(filter.Matches("window-exceeded"));
    EXPECT_FALSE(filter.Matches("window-balance"));
    EXPECT_FALSE(filter.Matches("address-mode"));
    EXPECT_TRUE(llvm::cantFail(RuleFilter::Parse("-window-*")).Matches("address-mode"));
    EXPECT_FALSE(llvm::cantFail(RuleFilter::Parse("")).Matches("address-mode"));
}

TEST(RuleFilter, RejectsAGlobThatMatchesNoRule) {
    auto filter{RuleFilter::Parse("windows-*")};
    ASSERT_FALSE(static_cast<bool>(filter));
    EXPECT_NE(llvm::toString(filter.takeError()).find("windows-*"), std::string::npos);
}

}  // namespace
}  // namespace tt::lint::contract
