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

    EXPECT_NE(text.find("violation: the parameter differs [operation-parameter]"), std::string::npos) << text;
    EXPECT_NE(text.find("note: initialized here"), std::string::npos) << text;
}

TEST(PrintText, CountsAssertionsThatDependOnTheHost) {
    const Finding assertion{
        .id = "library-assertion",
        .property = Property::kAssertions,
        .verdict = Verdict::kConditional,
        .message = "the library requires free space",
        .inputs = {"circular-buffers"}};
    auto window{assertion};
    window.id = "window-exceeded";
    window.property = Property::kWindows;
    window.message = "the page size is not known";
    auto undecided{assertion};
    undecided.verdict = Verdict::kUndecided;
    undecided.message = "the library requires a tile";
    ThreadReport report;
    report.findings = {assertion, assertion, window, undecided};

    std::string text;
    llvm::raw_string_ostream stream{text};
    PrintText(report, stream);

    EXPECT_EQ(text.find("free space"), std::string::npos) << text;
    EXPECT_NE(text.find("2 assertions of the library depend on circular-buffers"), std::string::npos) << text;
    EXPECT_NE(text.find("conditional: the page size is not known"), std::string::npos) << text;
    EXPECT_NE(text.find("undecided: the library requires a tile"), std::string::npos) << text;
}

}  // namespace
}  // namespace tt::lint::contract
