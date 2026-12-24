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

}  // namespace
}  // namespace tt::lint::contract
