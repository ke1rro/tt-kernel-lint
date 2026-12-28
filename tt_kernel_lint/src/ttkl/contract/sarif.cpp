#include <span>
#include <string>
#include <utility>
#include <vector>

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/JSON.h"

#include "ttkl/contract/report.hpp"

namespace tt::lint::contract {
namespace {

using llvm::json::Array;
using llvm::json::Object;

llvm::StringRef LevelOf(const Severity severity) {
    return severity == Severity::kRemark ? "note" : llvm::StringRef{SeverityName(severity)};
}

std::string UriOf(const llvm::StringRef path) {
    std::string uri{"file://"};
    for (const char character : path) {
        if (llvm::isAlnum(character) || llvm::StringRef{"-._~/"}.contains(character)) {
            uri += character;
        } else {
            uri += '%' + llvm::utohexstr(static_cast<unsigned char>(character), false, 2);
        }
    }
    return uri;
}

Array Locations(const std::vector<SourceFrame>& stack, const std::size_t kernel_frame, const std::string& message) {
    if (kernel_frame >= stack.size()) {
        return {};
    }
    const auto& frame{stack[kernel_frame]};
    Object physical{{"artifactLocation", Object{{"uri", UriOf(frame.file)}}}};
    if (frame.line != 0) {
        Object region{{"startLine", frame.line}};
        if (frame.column != 0) {
            region["startColumn"] = frame.column;
        }
        physical["region"] = std::move(region);
    }
    Object location{{"physicalLocation", std::move(physical)}};
    if (!message.empty()) {
        location["message"] = Object{{"text", message}};
    }
    return Array{std::move(location)};
}

Object Describe(const ThreadReport& report, const Finding& finding, const DiagnosticPolicy& policy) {
    Array related;
    for (const auto& event : finding.related) {
        for (auto& location : Locations(event.stack, event.kernel_frame, event.message)) {
            related.push_back(std::move(location));
        }
    }
    const auto role{ThreadRoleName(report.kernel.role)};
    return Object{
        {"ruleId", finding.id},
        {"level", LevelOf(policy.Apply(finding.id, finding.severity))},
        {"message",
         Object{{"text", finding.reason.empty() ? finding.message : finding.message + ": " + finding.reason}}},
        {"locations", Locations(finding.stack, finding.kernel_frame, "")},
        {"relatedLocations", std::move(related)},
        {"properties",
         Object{
             {"kernel", report.kernel.name},
             {"variant", report.kernel.variant},
             {"thread", llvm::StringRef{role}},
             {"architecture", llvm::StringRef{ArchitectureName(report.architecture)}},
             {"verdict", finding.detail},
             {"category", llvm::StringRef{CategoryName(finding.category)}}}}};
}

Array DescribeOmissions(const std::span<const ThreadReport> reports, const DiagnosticPolicy& policy) {
    Array notifications;
    for (const auto& report : reports) {
        const auto hidden{
            llvm::count_if(report.findings, [&](const Finding& finding) { return !policy.shown.Matches(finding.id); })};
        if (hidden == 0 && report.uncovered.empty()) {
            continue;
        }
        const auto text{
            report.kernel.name + "/" + report.kernel.variant + " " + std::string{ThreadRoleName(report.kernel.role)} +
            ": " + std::to_string(hidden) + " findings are hidden by the list of checks, " +
            std::to_string(report.uncovered.size()) + " places are not covered by the analysis"};
        notifications.push_back(Object{{"level", "warning"}, {"message", Object{{"text", text}}}});
    }
    return notifications;
}

}  // namespace

void PrintSarif(
    const std::span<const ThreadReport> reports,
    llvm::raw_ostream& stream,
    const bool is_complete,
    const DiagnosticPolicy& policy) {
    Array rules;
    for (const auto& rule : AllRules()) {
        rules.push_back(
            Object{
                {"id", llvm::StringRef{rule.id}},
                {"shortDescription", Object{{"text", llvm::StringRef{rule.summary}}}},
                {"help", Object{{"text", llvm::StringRef{rule.advice}}}}});
    }
    Array results;
    for (const auto& report : reports) {
        for (const auto& finding : report.findings) {
            if (policy.shown.Matches(finding.id)) {
                results.push_back(Describe(report, finding, policy));
            }
        }
    }
    Object driver{{"name", "tt-kernel-lint"}, {"rules", std::move(rules)}};
    Object run{
        {"tool", Object{{"driver", std::move(driver)}}},
        {"results", std::move(results)},
        {"invocations",
         Array{Object{
             {"executionSuccessful", is_complete},
             {"toolExecutionNotifications", DescribeOmissions(reports, policy)}}}}};
    stream << llvm::json::Value(
                  Object{
                      {"$schema", "https://json.schemastore.org/sarif-2.1.0.json"},
                      {"version", "2.1.0"},
                      {"runs", Array{std::move(run)}}})
           << '\n';
}

}  // namespace tt::lint::contract
