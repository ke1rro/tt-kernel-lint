#include "ttkl/contract/report.hpp"

#include <algorithm>
#include <map>
#include <utility>

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/JSON.h"

namespace tt::lint::contract {
namespace {

constexpr std::array<Property, kProperties> kAllProperties{
    Property::kConfiguration, Property::kWindows, Property::kSharedRegisters, Property::kAssertions};

std::string Format(const SourceFrame& frame) {
    return frame.function + "@" + llvm::StringRef{frame.file}.rsplit('/').second.str() + ":" +
           std::to_string(frame.line);
}

llvm::json::Array Format(const std::vector<SourceFrame>& stack) {
    llvm::json::Array frames;
    for (const auto& frame : stack) {
        frames.push_back(Format(frame));
    }
    return frames;
}

llvm::json::Object Locate(const std::vector<SourceFrame>& stack, const std::size_t kernel_frame) {
    if (kernel_frame >= stack.size()) {
        return llvm::json::Object{};
    }
    const auto& frame{stack[kernel_frame]};
    return llvm::json::Object{{"file", frame.file}, {"line", frame.line}, {"column", frame.column}};
}

llvm::json::Array Format(const std::vector<RelatedEvent>& events) {
    llvm::json::Array result;
    for (const auto& event : events) {
        result.push_back(
            llvm::json::Object{
                {"message", event.message},
                {"location", Locate(event.stack, event.kernel_frame)},
                {"stack", Format(event.stack)}});
    }
    return result;
}

llvm::json::Object Describe(const Finding& finding) {
    llvm::json::Object result{
        {"id", finding.id},
        {"property", llvm::StringRef{PropertyName(finding.property)}},
        {"verdict", finding.detail},
        {"kind", finding.event},
        {"clause", finding.clause},
        {"slot", finding.slot},
        {"expected", finding.expected},
        {"actual", finding.actual},
        {"message", finding.message},
        {"location", Locate(finding.stack, finding.kernel_frame)},
        {"stack", Format(finding.stack)},
        {"related", Format(finding.related)},
        {"path", llvm::json::Array(finding.path)},
        {"failed", llvm::json::Array(finding.failed)},
        {"unknown", llvm::json::Array(finding.unknown)}};
    if (!finding.operation.empty()) {
        result["operation"] = finding.operation;
    }
    if (finding.property == Property::kAssertions) {
        result["condition"] = finding.condition;
        result["explanation"] = finding.explanation;
        result["inputs"] = llvm::json::Array(finding.inputs);
    }
    return result;
}

void PrintStack(const std::vector<SourceFrame>& stack, const std::size_t kernel_frame, llvm::raw_ostream& stream) {
    for (std::size_t i{std::min(kernel_frame, stack.size())}; i-- > 0;) {
        stream << "  in " << stack[i].function << " (" << stack[i].file << ':' << stack[i].line << ")\n";
    }
}

void PrintLocation(const std::vector<SourceFrame>& stack, const std::size_t kernel_frame, llvm::raw_ostream& stream) {
    if (kernel_frame < stack.size()) {
        const auto& frame{stack[kernel_frame]};
        stream << frame.file << ':' << frame.line << ':' << frame.column << ": ";
    }
}

}  // namespace

std::string_view ArchitectureName(const Architecture architecture) {
    return architecture == Architecture::kBlackhole ? "blackhole" : "wormhole";
}

std::string_view PropertyName(const Property property) {
    switch (property) {
        case Property::kConfiguration: return "configuration";
        case Property::kWindows: return "windows";
        case Property::kSharedRegisters: return "shared-registers";
        case Property::kAssertions: return "assertions";
    }
    return "unknown";
}

std::string_view VerdictName(const Verdict verdict) {
    switch (verdict) {
        case Verdict::kSatisfied: return "satisfied";
        case Verdict::kConditional: return "conditional";
        case Verdict::kIncomplete: return "incomplete";
        case Verdict::kUndecided: return "undecided";
        case Verdict::kPossibleViolation: return "possible-violation";
        case Verdict::kViolation: return "violation";
    }
    return "unknown";
}

Verdict ThreadReport::Overall() const { return *std::max_element(properties.begin(), properties.end()); }

void PrintText(const ThreadReport& report, llvm::raw_ostream& stream) {
    std::map<std::pair<llvm::StringRef, llvm::StringRef>, std::vector<const Finding*>> conditions;
    for (const auto& finding : report.findings) {
        if (finding.verdict == Verdict::kConditional) {
            conditions[{finding.condition, finding.message}].push_back(&finding);
            continue;
        }
        PrintLocation(finding.stack, finding.kernel_frame, stream);
        stream << VerdictName(finding.verdict) << ": " << finding.message << " [" << finding.id << "]\n";
        PrintStack(finding.stack, finding.kernel_frame, stream);
        for (const auto& condition : finding.path) {
            stream << "  if " << condition << '\n';
        }
        for (const auto& event : finding.related) {
            PrintLocation(event.stack, event.kernel_frame, stream);
            stream << "note: " << event.message << '\n';
            PrintStack(event.stack, event.kernel_frame, stream);
        }
    }
    for (const auto& [text, findings] : conditions) {
        const auto& first{*findings.front()};
        PrintLocation(first.stack, first.kernel_frame, stream);
        stream << VerdictName(first.verdict) << ": " << first.message << " [" << first.id << "]";
        if (findings.size() > 1) {
            stream << " (first of " << findings.size() << " places)";
        }
        stream << '\n';
    }
    for (const auto& code : report.uncovered) {
        PrintLocation(code.stack, code.kernel_frame, stream);
        stream << "not covered: " << code.message << " [" << code.id << "]\n";
        PrintStack(code.stack, code.kernel_frame, stream);
    }
    stream << report.kernel.name << '/' << report.kernel.variant << ' ' << ThreadRoleName(report.kernel.role) << ' '
           << ArchitectureName(report.architecture) << ": " << VerdictName(report.Overall()) << " (";
    for (const auto property : kAllProperties) {
        stream << (property == kAllProperties.front() ? "" : ", ") << PropertyName(property) << ": "
               << VerdictName(report.properties.at(static_cast<std::size_t>(property)));
    }
    stream << ")\n";
}

void PrintJson(const ThreadReport& report, llvm::raw_ostream& stream) {
    llvm::json::Object properties;
    for (const auto property : kAllProperties) {
        properties[llvm::StringRef{PropertyName(property)}] =
            llvm::StringRef{VerdictName(report.properties.at(static_cast<std::size_t>(property)))};
    }
    llvm::json::Array findings;
    for (const auto& finding : report.findings) {
        findings.push_back(Describe(finding));
    }
    llvm::json::Array uncovered;
    for (const auto& code : report.uncovered) {
        uncovered.push_back(
            llvm::json::Object{
                {"id", code.id},
                {"message", code.message},
                {"location", Locate(code.stack, code.kernel_frame)},
                {"stack", Format(code.stack)}});
    }
    const auto& cost{report.cost};
    stream << llvm::json::Value(
                  llvm::json::Object{
                      {"kernel", report.kernel.name},
                      {"variant", report.kernel.variant},
                      {"role", llvm::StringRef{ThreadRoleName(report.kernel.role)}},
                      {"architecture", llvm::StringRef{ArchitectureName(report.architecture)}},
                      {"verdict", llvm::StringRef{VerdictName(report.Overall())}},
                      {"properties", std::move(properties)},
                      {"sites", std::move(findings)},
                      {"uncovered", std::move(uncovered)},
                      {"satisfied_sites", report.satisfied},
                      {"silenced_sites", report.silenced},
                      {"unreached_sites", report.unreached},
                      {"blocks", cost.blocks},
                      {"transfers", cost.transfers},
                      {"max_partitions", cost.max_partitions},
                      {"joined_blocks", cost.joined_blocks},
                      {"seconds",
                       llvm::json::Object{
                           {"attach", cost.attach_seconds},
                           {"parse", cost.parse_seconds},
                           {"optimize", cost.optimize_seconds},
                           {"solve", cost.solve_seconds}}}})
           << '\n';
}

}  // namespace tt::lint::contract
