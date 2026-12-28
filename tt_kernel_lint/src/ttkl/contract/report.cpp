#include "ttkl/contract/report.hpp"

#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <tuple>
#include <utility>

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SourceMgr.h"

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

llvm::json::Array Format(const std::vector<FailedRequirement>& failures) {
    llvm::json::Array result;
    for (const auto& failure : failures) {
        result.push_back(
            llvm::json::Object{
                {"requirement", failure.name},
                {"expected", failure.expected},
                {"actual", failure.actual},
                {"severity", llvm::StringRef{SeverityName(failure.severity)}},
                {"category", llvm::StringRef{CategoryName(failure.category)}},
                {"everywhere", failure.is_everywhere}});
    }
    return result;
}

llvm::json::Object Describe(const Finding& finding, const DiagnosticPolicy& policy) {
    llvm::json::Object result{
        {"id", finding.id},
        {"property", llvm::StringRef{PropertyName(finding.property)}},
        {"verdict", finding.detail},
        {"severity", llvm::StringRef{SeverityName(policy.Apply(finding.id, finding.severity))}},
        {"category", llvm::StringRef{CategoryName(finding.category)}},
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
        {"unknown", llvm::json::Array(finding.unknown)},
        {"failures", Format(finding.failures)}};
    if (!finding.reason.empty()) {
        result["reason"] = finding.reason;
    }
    if (!finding.operation.empty()) {
        result["operation"] = finding.operation;
    }
    if (finding.property == Property::kAssertions) {
        result["condition"] = finding.condition;
        result["explanation"] = finding.explanation;
    }
    if (finding.property == Property::kAssertions || !finding.inputs.empty()) {
        result["inputs"] = llvm::json::Array(finding.inputs);
    }
    return result;
}

std::string FormatPlace(const RelatedEvent& event) {
    if (event.stack.empty()) {
        return "";
    }
    return Format(event.kernel_frame < event.stack.size() ? event.stack[event.kernel_frame] : event.stack.back());
}

using FindingGroup = std::vector<const Finding*>;

std::string ReplaceSlot(const Finding& finding, const std::string& text) {
    auto message{finding.message};
    const auto position{finding.slot.empty() ? std::string::npos : message.find(finding.slot)};
    return position == std::string::npos ? message : message.replace(position, finding.slot.size(), text);
}

bool IsSamePlace(const Finding& left, const Finding& right) {
    return left.kernel_frame < left.stack.size() && right.kernel_frame < right.stack.size() &&
           left.stack[left.kernel_frame] == right.stack[right.kernel_frame];
}

std::vector<FindingGroup> GroupByCause(const std::vector<Finding>& findings, const DiagnosticPolicy& policy) {
    using Cause = std::tuple<Severity, Severity, Verdict, llvm::StringRef, std::string, std::string>;
    std::map<Cause, FindingGroup> groups;
    for (const auto& finding : findings) {
        const auto origin{finding.related.empty() ? "" : FormatPlace(finding.related.front())};
        groups[{policy.Apply(finding.id, finding.severity),
                finding.severity,
                finding.verdict,
                finding.id,
                ReplaceSlot(finding, ""),
                origin}]
            .push_back(&finding);
    }
    std::vector<FindingGroup> result;
    result.reserve(groups.size());
    for (auto& [cause, group] : groups) {
        result.push_back(std::move(group));
    }
    llvm::sort(result, [&](const FindingGroup& left, const FindingGroup& right) {
        const auto& first{*left.front()};
        const auto& second{*right.front()};
        const auto rank{[&](const Finding& finding) {
            return std::pair{policy.Apply(finding.id, finding.severity), finding.verdict};
        }};
        return rank(first) != rank(second) ? rank(first) > rank(second) : &first < &second;
    });
    return result;
}

using Kind = llvm::SourceMgr::DiagKind;

Kind KindOf(const Severity severity) {
    switch (severity) {
        case Severity::kRemark: return Kind::DK_Remark;
        case Severity::kWarning: return Kind::DK_Warning;
        case Severity::kError: return Kind::DK_Error;
    }
    return Kind::DK_Error;
}

class TextPrinter {
    static constexpr std::size_t kMaxPlaces{5};
    static constexpr std::size_t kMaxCauses{2};

    llvm::raw_ostream& stream_;
    const TextOptions& options_;
    llvm::SourceMgr sources_;
    std::map<std::string, std::unique_ptr<llvm::MemoryBuffer>> files_;

    std::string LineOf(const SourceFrame& frame) {
        auto [entry, is_new]{files_.try_emplace(frame.file)};
        if (is_new) {
            if (auto buffer{llvm::MemoryBuffer::getFile(frame.file, /*IsText=*/true)}) {
                entry->second = std::move(*buffer);
            }
        }
        auto rest{entry->second != nullptr ? entry->second->getBuffer() : llvm::StringRef{}};
        for (unsigned line{1}; line < frame.line; ++line) {
            rest = rest.split('\n').second;
        }
        return rest.split('\n').first.rtrim('\r').str();
    }

    void Emit(const Kind kind, const SourceFrame* const frame, const std::string& message, const bool shows_source) {
        const auto line{frame != nullptr && shows_source ? LineOf(*frame) : std::string{}};
        const bool has_source{frame != nullptr && frame->column != 0 && frame->column <= line.size()};
        const std::string place{
            frame == nullptr ? ""
                             : frame->file + ":" + std::to_string(frame->line) +
                                   (frame->column != 0 ? ":" + std::to_string(frame->column) : "")};
        const llvm::SMDiagnostic diagnostic{
            sources_,
            llvm::SMLoc{},
            has_source ? frame->file : place,
            has_source ? static_cast<int>(frame->line) : -1,
            has_source ? static_cast<int>(frame->column) - 1 : -1,
            kind,
            message,
            line,
            {}};
        diagnostic.print(nullptr, stream_, options_.color);
    }

    static const SourceFrame* FrameAt(const std::vector<SourceFrame>& stack, const std::size_t kernel_frame) {
        return kernel_frame < stack.size() ? &stack[kernel_frame] : nullptr;
    }

    void PrintCalls(const std::vector<SourceFrame>& stack, const std::size_t kernel_frame) {
        if (options_.verbose) {
            for (std::size_t i{std::min(kernel_frame, stack.size())}; i-- > 0;) {
                stream_ << "  in " << stack[i].function << " (" << stack[i].file << ':' << stack[i].line << ")\n";
            }
        }
    }

    static bool FailsEverywhere(const Finding& finding) {
        const auto is_everywhere{[&](const FailedRequirement& failure) {
            return failure.is_everywhere && failure.severity == finding.severity;
        }};
        return finding.verdict == Verdict::kViolation &&
               (finding.failures.empty() || llvm::any_of(finding.failures, is_everywhere));
    }

    void PrintOtherRequirements(const Finding& finding) {
        std::set<llvm::StringRef> weaker;
        for (const auto& failure : finding.failures) {
            if (failure.severity < finding.severity) {
                weaker.insert(llvm::StringRef{failure.name}.split(':').second);
            }
        }
        if (!weaker.empty()) {
            Emit(Kind::DK_Note, nullptr, "there is also a warning here about " + llvm::join(weaker, ", "), false);
        }
        if (!finding.unknown.empty()) {
            Emit(Kind::DK_Note, nullptr, "not decided here: " + llvm::join(finding.unknown, ", "), false);
        }
    }

    void PrintOtherPlaces(const FindingGroup& findings, const std::string& known_slot) {
        FindingGroup places;
        std::vector<std::set<std::string>> slots;
        for (const auto* const finding : findings) {
            const auto place{
                llvm::find_if(places, [&](const Finding* other) { return IsSamePlace(*other, *finding); })};
            const auto index{static_cast<std::size_t>(place - places.begin())};
            if (place == places.end()) {
                places.push_back(finding);
                slots.emplace_back();
            }
            slots[index].insert(finding->slot);
        }
        const auto shown{std::min(places.size(), kMaxPlaces)};
        for (std::size_t i{0}; i < shown; ++i) {
            const bool is_same{slots[i] == std::set<std::string>{known_slot}};
            const auto message{
                is_same ? "the same applies here" : "the same applies to " + llvm::join(slots[i], ", ") + " here"};
            Emit(Kind::DK_Note, FrameAt(places[i]->stack, places[i]->kernel_frame), message, false);
        }
        if (shown < places.size()) {
            stream_ << "  and at " << places.size() - shown << " more places\n";
        }
    }

    void PrintCauses(const std::vector<RelatedEvent>& events) {
        const auto shown{options_.verbose ? events.size() : std::min(events.size(), kMaxCauses)};
        for (std::size_t i{0}; i < shown; ++i) {
            const auto& event{events[i]};
            const auto* const doubt{events.size() > 1 ? " (one of several possible causes)" : ""};
            Emit(Kind::DK_Note, FrameAt(event.stack, event.kernel_frame), event.message + doubt, false);
            PrintCalls(event.stack, event.kernel_frame);
        }
    }

public:
    TextPrinter(llvm::raw_ostream& stream, const TextOptions& options) : stream_(stream), options_(options) {}

    void Print(const FindingGroup& group) {
        const auto& first{*group.front()};
        const auto severity{options_.policy.Apply(first.id, first.severity)};
        const auto* const place{FrameAt(first.stack, first.kernel_frame)};
        const auto* const origin{severity != first.severity ? ",-warnings-as-errors" : ""};
        std::set<std::string> slots;
        FindingGroup others;
        for (const auto* const finding : group) {
            if (finding == &first || IsSamePlace(*finding, first)) {
                slots.insert(finding->slot);
            } else {
                others.push_back(finding);
            }
        }
        const auto message{ReplaceSlot(first, llvm::join(slots, ", "))};
        Emit(KindOf(severity), place, message + " [" + first.id + origin + "]", true);
        PrintCalls(first.stack, first.kernel_frame);
        if (severity != Severity::kRemark) {
            if (!first.path.empty() && (options_.verbose || !FailsEverywhere(first))) {
                const auto path{llvm::join(first.path, " and ")};
                Emit(Kind::DK_Note, nullptr, "found on the path where " + path, false);
            }
            PrintCauses(first.related);
            PrintOtherRequirements(first);
            if (!first.reason.empty()) {
                Emit(Kind::DK_Note, nullptr, "this may be harmless: " + first.reason, false);
            }
            if (const auto* const rule{FindRule(first.id)}) {
                Emit(Kind::DK_Note, nullptr, "suggestion: " + std::string{rule->advice}, false);
            }
        }
        PrintOtherPlaces(others, first.slot);
    }

    void Print(const std::vector<UncoveredCode>& uncovered) {
        std::set<std::pair<llvm::StringRef, std::vector<SourceFrame>>> printed;
        for (const auto& code : uncovered) {
            const auto callers{code.stack.begin() + (code.stack.size() > 1 ? 1 : 0)};
            if (options_.policy.shown.Matches(code.id) &&
                printed.emplace(code.id, std::vector(callers, code.stack.end())).second) {
                const auto* const place{FrameAt(code.stack, code.kernel_frame)};
                Emit(Kind::DK_Remark, place, "not covered: " + code.message + " [" + code.id + "]", true);
                PrintCalls(code.stack, code.kernel_frame);
            }
        }
    }
};

void PrintHidden(const ThreadReport& report, const TextOptions& options, llvm::raw_ostream& stream) {
    std::size_t filtered{0};
    std::size_t open{0};
    std::set<llvm::StringRef> inputs;
    for (const auto& finding : report.findings) {
        if (finding.severity != Severity::kRemark) {
            filtered += options.policy.shown.Matches(finding.id) ? 0 : 1;
        } else if (!options.verbose) {
            ++open;
            inputs.insert(finding.inputs.begin(), finding.inputs.end());
        }
    }
    if (filtered != 0) {
        stream << "note: the list of checks hides " << filtered << " errors and warnings\n";
    }
    if (open != 0) {
        stream << "note: " << open << " checks are not decided";
        if (!inputs.empty()) {
            stream << ", they depend on ";
            llvm::interleaveComma(inputs, stream);
        }
        stream << "; --verbose lists them\n";
    }
    if (!options.verbose && !report.uncovered.empty()) {
        stream << "note: " << report.uncovered.size() << " places are not covered; --verbose lists them\n";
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

void PrintText(const ThreadReport& report, llvm::raw_ostream& stream, const TextOptions& options) {
    TextPrinter printer{stream, options};
    for (const auto& group : GroupByCause(report.findings, options.policy)) {
        const auto& first{*group.front()};
        const bool is_wanted{options.verbose || first.severity != Severity::kRemark};
        if (is_wanted && options.policy.shown.Matches(first.id)) {
            printer.Print(group);
        }
    }
    if (options.verbose) {
        printer.Print(report.uncovered);
    }
    PrintHidden(report, options, stream);
    stream << report.kernel.name << '/' << report.kernel.variant << ' ' << ThreadRoleName(report.kernel.role) << ' '
           << ArchitectureName(report.architecture) << ": " << VerdictName(report.Overall()) << " (";
    for (const auto property : kAllProperties) {
        stream << (property == kAllProperties.front() ? "" : ", ") << PropertyName(property) << ": "
               << VerdictName(report.properties.at(static_cast<std::size_t>(property)));
    }
    stream << ")\n";
}

void PrintJson(const ThreadReport& report, llvm::raw_ostream& stream, const DiagnosticPolicy& policy) {
    llvm::json::Object properties;
    for (const auto property : kAllProperties) {
        properties[llvm::StringRef{PropertyName(property)}] =
            llvm::StringRef{VerdictName(report.properties.at(static_cast<std::size_t>(property)))};
    }
    llvm::json::Array findings;
    for (const auto& finding : report.findings) {
        findings.push_back(Describe(finding, policy));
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
