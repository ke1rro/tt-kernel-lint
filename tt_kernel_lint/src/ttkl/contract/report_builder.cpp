#include "report_builder.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <tuple>
#include <utility>

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Analysis/CFG.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/InstrTypes.h"
#include "llvm/Support/Path.h"

#include "ttkl/contract/thread_input.hpp"
#include "call_frame.hpp"

namespace tt::lint::contract {
namespace {

using llvm::StringRef;
using ValueKind = AbstractValue::Kind;

constexpr StringRef kHooksFile{"/sanitizer/api.h"};

constexpr std::array<StringRef, kWindowKinds> kWindowNames{
    "DestSection", "ReadableTiles", "WritableTiles", "UnmatchedSection"};

constexpr StringRef EventName(const HookKind kind) {
    switch (kind) {
        case HookKind::kConfigure: return "configure";
        case HookKind::kReconfigure: return "reconfigure";
        case HookKind::kInit: return "init";
        case HookKind::kExecute: return "execute";
        case HookKind::kUninit: return "uninit";
        case HookKind::kKeep: return "keep";
        case HookKind::kUnsupported: return "unsupported";
        case HookKind::kThreadInit: return "thread-init";
        case HookKind::kSilentPush: return "silent-push";
        case HookKind::kSilentPop: return "silent-pop";
        case HookKind::kWindowOpen: return "open";
        case HookKind::kWindowUse: return "use";
        case HookKind::kWindowCover: return "cover";
        case HookKind::kWindowClose: return "close";
        case HookKind::kWindowSet: return "set";
        case HookKind::kWindowDrop: return "drop";
        case HookKind::kWindowUnstated: return "unstated-use";
        case HookKind::kWindowBase: return "base";
        case HookKind::kOperationEnter: return "enter";
        case HookKind::kOperationLeave: return "leave";
        case HookKind::kRegisterUse: return "register-use";
        case HookKind::kAssertion: return "assert";
        case HookKind::kWrite: return "write";
        case HookKind::kOpaque: return "opaque-call";
        case HookKind::kExit: return "exit";
    }
    return "unknown";
}

constexpr StringRef ClauseName(const Clause clause) {
    switch (clause) {
        case Clause::kSeat: return "seat";
        case Clause::kLive: return "live";
        case Clause::kField: return "field";
        case Clause::kSnapshot: return "snapshot";
        case Clause::kTeardown: return "teardown";
        case Clause::kWindow: return "window";
        case Clause::kBalance: return "balance";
        case Clause::kAssertion: return "assertion";
        case Clause::kOwner: return "owner";
        case Clause::kAddressMode: return "address-mode";
        case Clause::kStartup: return "startup";
    }
    return "unknown";
}

constexpr Property PropertyOf(const Clause clause) {
    switch (clause) {
        case Clause::kSeat:
        case Clause::kLive:
        case Clause::kField:
        case Clause::kSnapshot:
        case Clause::kTeardown:
        case Clause::kStartup: return Property::kConfiguration;
        case Clause::kWindow:
        case Clause::kBalance: return Property::kWindows;
        case Clause::kAssertion: return Property::kAssertions;
        case Clause::kOwner:
        case Clause::kAddressMode: return Property::kSharedRegisters;
    }
    return Property::kConfiguration;
}

StringRef DiagnosticId(const Clause clause, const Slot slot) {
    switch (clause) {
        case Clause::kSeat: return "operation-not-initialized";
        case Clause::kLive: return "operation-uninitialized";
        case Clause::kField: return slot.bank == Bank::kOperand ? "operand-configuration" : "operation-parameter";
        case Clause::kSnapshot: return "stale-operand-configuration";
        case Clause::kTeardown: return "missing-uninit";
        case Clause::kWindow: return "window-exceeded";
        case Clause::kBalance: return "window-balance";
        case Clause::kAssertion: return "library-assertion";
        case Clause::kOwner: return "shared-register-owner";
        case Clause::kAddressMode: return "address-mode";
        case Clause::kStartup: return "missing-startup";
    }
    return "unknown";
}

struct GapDescription {
    StringRef id;
    StringRef message;
    std::array<bool, kProperties> affects;
};

GapDescription DescribeGap(const CoverageGap::Kind kind) {
    using GapKind = CoverageGap::Kind;
    switch (kind) {
        case GapKind::kOpaqueCall:
            return {"opaque-call", "a call that cannot be analyzed may change any state", {true, true, true, true}};
        case GapKind::kNoContract:
            return {"no-contract", "the library reports no contract for this function", {true, true, false, false}};
        case GapKind::kUnstatedBufferUse:
            return {
                "unstated-buffer-use",
                "no contract states which tiles this function accesses",
                {false, true, false, false}};
        case GapKind::kUncoveredWrite:
            return {
                "uncovered-write", "a write to configuration that no contract describes", {true, false, false, false}};
        case GapKind::kUndecodedWrite:
            return {
                "undecoded-instruction",
                "an instruction or address that is not known at compile time",
                {true, false, true, false}};
        case GapKind::kUnscopedRegisterRead:
            return {
                "unscoped-register-read",
                "a read of an SFPU constant or replay slot that belongs to no known operation",
                {false, false, true, false}};
        case GapKind::kUnknownAssembly:
            return {"unknown-assembly", "inline assembly with an unknown effect", {true, false, true, false}};
        case GapKind::kUntracedStore:
            return {
                "untraced-store",
                "a volatile store whose address is not known at compile time",
                {true, false, false, false}};
        case GapKind::kEndlessKernel:
            return {
                "endless-kernel",
                "the kernel never ends, so what it leaves open is not checked",
                {true, true, false, false}};
        case GapKind::kUnbalancedSilentZone:
            return {"unbalanced-silent-zone", "silent zones are not balanced", {true, true, true, true}};
    }
    return {"unknown", "unknown", {true, true, true, true}};
}

std::string ShortName(const StringRef name) { return name.substr(name.rfind(':') + 1).str(); }

std::vector<SourceFrame> StackOf(const llvm::Instruction& site) {
    std::vector<SourceFrame> stack;
    for (const llvm::DILocation* place{site.getDebugLoc()}; place != nullptr; place = place->getInlinedAt()) {
        llvm::SmallString<256> path{place->getFilename()};
        if (!llvm::sys::path::is_absolute(path)) {
            path = place->getDirectory();
            llvm::sys::path::append(path, place->getFilename());
        }
        llvm::sys::path::remove_dots(path, true);
        stack.push_back(
            {place->getScope()->getSubprogram()->getName().split('<').first.str(),
             std::string{path},
             place->getLine(),
             place->getColumn()});
    }
    const auto described{
        llvm::find_if(stack, [](const SourceFrame& frame) { return !StringRef{frame.file}.ends_with(kHooksFile); })};
    if (described != stack.end()) {
        stack.erase(stack.begin(), described);
    }
    return stack;
}

std::size_t KernelFrame(const std::vector<SourceFrame>& stack) {
    const auto found{llvm::find_if(stack, [](const SourceFrame& frame) { return !IsLibraryFile(frame.file); })};
    return static_cast<std::size_t>(found - stack.begin());
}

class Describer {
    const Names& names_;
    std::span<const std::string> operations_;

    [[nodiscard]] std::string OwnerName(StringRef owner) const {
        owner.consume_front("ttkl::marker::Owner<");
        owner.consume_back(">");
        llvm::SmallVector<StringRef, 8> arguments;
        owner.split(arguments, ',');
        for (auto& argument : arguments) {
            argument = argument.trim().rtrim("ul");
        }
        std::uint32_t id{0};
        if (arguments.front().getAsInteger(10, id) || id >= operations_.size()) {
            return owner.str();
        }
        const auto values{llvm::join(llvm::drop_begin(arguments), ", ")};
        return values.empty() ? operations_[id] : operations_[id] + "<" + values + ">";
    }

public:
    Describer(const Names& names, const std::span<const std::string> operations) :
        names_(names), operations_(operations) {}

    [[nodiscard]] std::string Operation(const Hook& hook) const {
        if (hook.kind == HookKind::kRegisterUse) {
            return hook.registers.owner == kNoOwner ? "SFPU code" : OwnerName(names_.Get(hook.registers.owner));
        }
        const bool has_operation{
            hook.kind == HookKind::kInit || hook.kind == HookKind::kExecute || hook.kind == HookKind::kUninit};
        return has_operation ? ShortName(names_.Get(hook.operation)) : "";
    }

    [[nodiscard]] std::string State(const Clause clause, const Slot slot) const {
        if (clause == Clause::kAssertion) {
            return "condition";
        }
        if (slot.bank == Bank::kWindow) {
            return (kWindowNames.at(slot.field / kWindowInstances) + "[" + llvm::Twine(slot.field % kWindowInstances) +
                    "]")
                .str();
        }
        if (slot.bank == Bank::kRegister) {
            if (slot.field >= kFirstAddressMode) {
                return "ADDR_MOD_" + std::to_string(slot.field - kFirstAddressMode);
            }
            if (slot.field >= kFirstDataRegister) {
                return "LReg[" + std::to_string(slot.field - kFirstDataRegister) + "]";
            }
            if (slot.field >= kFirstReplayRegister) {
                return "Replay[" + std::to_string(slot.field - kFirstReplayRegister) + "]";
            }
            const bool is_constant{slot.field >= kFirstProgrammableConstant};
            return (is_constant ? "LReg[" : "SfpuMacroConfig[") + std::to_string(slot.field) + "]";
        }
        if (slot.bank == Bank::kOperand && slot.field == kStartupField) {
            return "startup";
        }
        if (slot.bank == Bank::kControl) {
            constexpr std::array<StringRef, 3> kControls{"seat", "status", "teardown"};
            return slot.unit == kThreadUnit ? (kWindowNames.at(slot.field) + "[?]").str()
                                            : kControls.at(slot.field).str();
        }
        return ShortName(names_.Get(slot.field));
    }

    [[nodiscard]] std::string Value(const Slot slot, const AbstractValue value) const {
        switch (value.kind) {
            case ValueKind::kUnset: return "unset";
            case ValueKind::kUnknown: return "unknown";
            case ValueKind::kSymbol: return "symbolic";
            case ValueKind::kAtLeast: return ">=" + std::to_string(value.bits);
            case ValueKind::kConstant: break;
        }
        if (slot.bank == Bank::kRegister && slot.field < kFirstAddressMode) {
            return OwnerName(names_.Get(value.bits));
        }
        const bool is_operation{slot.bank == Bank::kControl && slot.unit != kThreadUnit && slot.field != kStatusField};
        return is_operation ? ShortName(names_.Get(value.bits)) : std::to_string(value.bits);
    }

    [[nodiscard]] std::vector<std::string> List(const std::set<std::pair<Clause, Slot>>& requirements) const {
        std::vector<std::string> result;
        for (const auto& [clause, slot] : requirements) {
            auto text{(ClauseName(clause) + ":" + State(clause, slot)).str()};
            if (!llvm::is_contained(result, text)) {
                result.push_back(std::move(text));
            }
        }
        return result;
    }
};

std::string Phrase(const std::string& value, const StringRef unset) {
    if (value == "unset") {
        return unset.str();
    }
    if (value == "unknown") {
        return "a value that the analysis does not know";
    }
    if (value == "symbolic") {
        return "a value computed at run time";
    }
    return StringRef{value}.starts_with(">=") ? "at least " + value.substr(2) : value;
}

std::string ExplainAssertion(const Finding& finding) {
    auto text{"the library requires " + finding.condition};
    if (!finding.explanation.empty()) {
        text += " (" + finding.explanation + ")";
    }
    if (finding.verdict == Verdict::kConditional) {
        return text + ", which depends on " + llvm::join(finding.inputs, " and ");
    }
    return text + (finding.verdict == Verdict::kUndecided ? ", which the analysis cannot decide" : ", which is false");
}

std::string DescribeAddressMode(const StringRef value, const std::string& phrase) {
    if (value == "unset") {
        return "still holds what the previous kernel left";
    }
    return value == "unknown" ? "may have been programmed by another operation since" : "holds " + phrase;
}

std::string Explain(const Finding& finding, const Hook& hook, const Clause clause, const ThreadRole role) {
    if (finding.verdict == Verdict::kConditional && clause != Clause::kAssertion) {
        return "whether the thread holds enough of " + finding.slot + " here depends on " +
               llvm::join(finding.inputs, " and ");
    }
    const bool is_certain{finding.verdict != Verdict::kUndecided};
    const auto expected{Phrase(finding.expected, "nothing")};
    const auto actual{Phrase(finding.actual, "nothing")};
    const std::string holds{is_certain ? "" : "cannot decide whether "};
    switch (clause) {
        case Clause::kSeat:
            return is_certain ? finding.operation + " is used, but " + actual + " is initialized"
                              : holds + finding.operation + " is initialized before this use";
        case Clause::kLive: return holds + finding.operation + " is used after it was uninitialized";
        case Clause::kField:
            return finding.id == "operand-configuration" ? finding.operation + " needs " + finding.slot + " to be " +
                                                               expected + ", but it is configured to " + actual
                                                         : finding.operation + " is used with " + finding.slot + " " +
                                                               expected + ", but it was initialized with " + actual;
        case Clause::kSnapshot:
            return finding.operation + " was initialized when " + finding.slot + " was " + expected +
                   ", but now it is " + actual;
        case Clause::kTeardown:
            return hook.kind == HookKind::kExit
                       ? holds + actual + " is still initialized when the kernel ends"
                       : finding.operation + " is initialized before " + actual + " is uninitialized";
        case Clause::kWindow:
            return hook.kind == HookKind::kWindowUse
                       ? "tile " + expected + " of " + finding.slot + " is used, but the thread holds " +
                             Phrase(finding.actual, "0") + " tiles"
                       : "the first " + expected + " tiles of " + finding.slot + " are used, but the thread holds " +
                             Phrase(finding.actual, "0");
        case Clause::kBalance:
            if (hook.kind == HookKind::kExit && finding.slot.starts_with("UnmatchedSection")) {
                const bool is_math{role == ThreadRole::kMath};
                return holds + "the " + (is_math ? "pack" : "math") + " thread ends " +
                       (finding.actual == "unknown" ? "" : actual + " ") +
                       "more sections of the destination register than the " + (is_math ? "math" : "pack") + " thread";
            }
            if (hook.kind == HookKind::kExit) {
                return holds + finding.slot + " is still held when the kernel ends";
            }
            if (hook.kind == HookKind::kWindowDrop) {
                return finding.slot + " is released, but the thread holds " + Phrase(finding.actual, "0") + " tiles";
            }
            return expected + " tiles of " + finding.slot + " are given back, but the thread holds " +
                   Phrase(finding.actual, "0");
        case Clause::kAssertion: return ExplainAssertion(finding);
        case Clause::kOwner:
            return finding.operation + " relies on " + finding.slot +
                   (finding.actual == "unknown" ? ", which another operation may have loaded since"
                                                : ", which was last loaded by " + actual);
        case Clause::kStartup:
            return holds + finding.operation + " is used" + (is_certain ? " before " : " after ") +
                   "compute_kernel_hw_startup or another full configuration of the thread";
        case Clause::kAddressMode:
            return finding.operation + " moves through the tile with " + finding.slot + ", but it " +
                   DescribeAddressMode(finding.actual, actual) +
                   (finding.expected == "unknown" ? "" : " instead of " + expected);
    }
    return "";
}

std::string DescribeChange(const Hook& hook, const std::string& operation, const std::string& slot) {
    switch (hook.kind) {
        case HookKind::kInit: return operation + " is initialized here";
        case HookKind::kExecute: return operation + " is used here";
        case HookKind::kUninit: return operation + " is uninitialized here";
        case HookKind::kConfigure:
        case HookKind::kReconfigure: return slot + " is configured here";
        case HookKind::kRegisterUse: return operation + " loads " + slot + " here";
        case HookKind::kWrite: return "an instruction that no contract describes may change " + slot + " here";
        case HookKind::kOpaque: return "a call that cannot be analyzed may change " + slot + " here";
        case HookKind::kWindowOpen: return "tiles of " + slot + " are acquired here";
        case HookKind::kWindowSet: return "a section of the destination register ends here";
        case HookKind::kWindowClose:
        case HookKind::kWindowDrop: return "tiles of " + slot + " are given back here";
        default: return slot + " changes here";
    }
}

bool IsSameChange(const RelatedEvent& left, const RelatedEvent& right) {
    return left.message == right.message && left.stack.size() == right.stack.size() && left.stack.size() > 1 &&
           std::equal(left.stack.begin() + 1, left.stack.end(), right.stack.begin() + 1);
}

std::vector<RelatedEvent> FindRelated(
    const SolverResult& result,
    const Describer& describer,
    const Hook& hook,
    const Slot slot,
    const std::string& name) {
    std::vector<RelatedEvent> events;
    for (const auto& site : llvm::reverse(result.sites)) {
        const auto& candidate{*site.hook};
        if (events.size() == kMaxRelatedEvents) {
            break;
        }
        if (candidate.kind != HookKind::kThreadInit && &candidate != &hook && MayChange(candidate, slot) &&
            llvm::isPotentiallyReachable(candidate.site, hook.site)) {
            RelatedEvent event{
                DescribeChange(candidate, describer.Operation(candidate), name), StackOf(*candidate.site), 0};
            event.kernel_frame = KernelFrame(event.stack);
            if (llvm::none_of(events, [&](const RelatedEvent& known) { return IsSameChange(known, event); })) {
                events.push_back(std::move(event));
            }
        }
    }
    return events;
}

std::pair<Verdict, StringRef> Judge(const SiteReport& site) {
    if (site.violated != 0) {
        return site.satisfied + site.undecided + site.silenced == 0
                   ? std::pair{Verdict::kViolation, StringRef{"violated-on-all-states"}}
                   : std::pair{Verdict::kPossibleViolation, StringRef{"violated-on-some-states"}};
    }
    return site.witness.in_last_iteration
               ? std::pair{Verdict::kPossibleViolation, StringRef{"violated-in-last-iteration"}}
               : std::pair{Verdict::kUndecided, StringRef{"undecided"}};
}

void DescribeAssertion(const llvm::CallBase& assertion, const OriginTracer& tracer, Finding& finding) {
    StringRef text;
    if (llvm::getConstantStringInfo(assertion.getArgOperand(1), text)) {
        finding.condition = text;
    }
    if (llvm::getConstantStringInfo(assertion.getArgOperand(2), text)) {
        finding.explanation = text;
    }
    const auto origin{tracer.Trace(*assertion.getArgOperand(0))};
    for (const auto input : origin.inputs) {
        finding.inputs.emplace_back(ThreadInputName(input));
    }
    const bool is_open{
        finding.verdict == Verdict::kUndecided ||
        (finding.verdict == Verdict::kPossibleViolation && origin.inputs.contains(ThreadInput::kHardware))};
    if (is_open && !origin.inputs.empty() && !origin.is_partial) {
        finding.verdict = Verdict::kConditional;
        finding.detail = "depends-on-input";
    }
}

void DescribeWindow(const SiteReport& site, const OriginTracer& tracer, Finding& finding) {
    if (finding.verdict != Verdict::kUndecided || !site.compares_known_numbers) {
        return;
    }
    std::set<ThreadInput> inputs;
    for (const auto* const value : site.compared_values) {
        const auto origin{tracer.Trace(*value)};
        if (origin.is_partial) {
            return;
        }
        inputs.insert(origin.inputs.begin(), origin.inputs.end());
    }
    if (inputs.empty()) {
        return;
    }
    for (const auto input : inputs) {
        finding.inputs.emplace_back(ThreadInputName(input));
    }
    finding.verdict = Verdict::kConditional;
    finding.detail = "depends-on-input";
}

struct Assessment {
    Severity severity{Severity::kError};
    Category category{Category::kProtocol};
    std::string reason;
};

bool IsOtherVariant(const StringRef left, const StringRef right) {
    return left != right && left.split('<').first == right.split('<').first;
}

Assessment AssessRegister(const Hook& hook, const Requirement& requirement, const Describer& describer) {
    const auto index{requirement.slot.field};
    const bool is_constant{index >= kFirstProgrammableConstant && index <= kLastProgrammableConstant};
    const bool has_known_content{llvm::any_of(hook.registers.expected_contents, [&](const RegisterContent& entry) {
        return entry.index == index && entry.content.has_value();
    })};
    const auto expected{describer.Value(requirement.slot, requirement.expected)};
    const auto actual{describer.Value(requirement.slot, requirement.actual)};
    if (!is_constant || has_known_content || !IsOtherVariant(expected, actual)) {
        return {};
    }
    return {
        Severity::kWarning,
        Category::kUnverifiedValue,
        "the init function of " + actual + " may load the same constants, but this thread never loads those of " +
            expected + ", so the analysis cannot compare them"};
}

Assessment Assess(
    const Hook& hook,
    const Requirement& requirement,
    const Describer& describer,
    const std::span<const UncertainConsequence> consequences) {
    if (requirement.clause == Clause::kAssertion) {
        return {Severity::kError, Category::kApiContract, ""};
    }
    if (requirement.clause == Clause::kOwner) {
        return AssessRegister(hook, requirement, describer);
    }
    if (requirement.clause != Clause::kField) {
        return {};
    }
    const auto name{describer.State(requirement.clause, requirement.slot)};
    const auto applies{[&](const UncertainConsequence& entry) {
        const auto is_listed{[&](const AbstractValue& value) {
            return entry.values.empty() ||
                   (value.kind == ValueKind::kConstant && llvm::is_contained(entry.values, value.bits));
        }};
        return entry.field == name && requirement.actual.kind != ValueKind::kUnset && is_listed(requirement.expected) &&
               is_listed(requirement.actual);
    }};
    const auto entry{llvm::find_if(consequences, applies)};
    return entry != consequences.end() ? Assessment{Severity::kWarning, entry->category, entry->reason} : Assessment{};
}

Assessment AssessOpen(const Verdict verdict) {
    const bool depends_on_input{verdict == Verdict::kConditional};
    return {Severity::kRemark, depends_on_input ? Category::kInputDependent : Category::kAnalysisLimit, ""};
}

struct Primary {
    Requirement requirement;
    std::vector<std::string> path;
    Assessment assessment;
};

std::uint32_t StatesOf(const SiteReport& site, const Requirement& requirement) {
    std::uint32_t states{0};
    for (const auto& failure : site.failures) {
        const auto& other{failure.requirement};
        states += other.clause == requirement.clause && other.slot == requirement.slot ? failure.states : 0;
    }
    return states;
}

Primary SelectPrimary(
    const SiteReport& site,
    const Describer& describer,
    const std::span<const UncertainConsequence> consequences,
    std::vector<FailedRequirement>& failures) {
    const auto reaching{site.satisfied + site.violated + site.undecided + site.silenced};
    Primary primary{site.witness, site.path, Assess(*site.hook, site.witness, describer, consequences)};
    for (const auto& failure : site.failures) {
        const auto& requirement{failure.requirement};
        auto assessment{Assess(*site.hook, requirement, describer, consequences)};
        failures.push_back(
            {(ClauseName(requirement.clause) + ":" + describer.State(requirement.clause, requirement.slot)).str(),
             describer.Value(requirement.slot, requirement.expected),
             describer.Value(requirement.slot, requirement.actual),
             assessment.severity,
             assessment.category,
             StatesOf(site, requirement) == reaching});
        if (assessment.severity > primary.assessment.severity) {
            primary = {requirement, failure.path, std::move(assessment)};
        }
    }
    return primary;
}

void Raise(ThreadReport& report, const Property property, const Verdict verdict) {
    auto& current{report.properties.at(static_cast<std::size_t>(property))};
    current = std::max(current, verdict);
}

}  // namespace

void DescribeResult(
    llvm::Function& function,
    const SolverResult& result,
    const Names& names,
    const std::span<const std::string> operations,
    const std::span<const UncertainConsequence> consequences,
    ThreadReport& report) {
    const Describer describer{names, operations};
    const OriginTracer tracer{function};
    for (const auto& site : result.sites) {
        if (site.silenced != 0) {
            ++report.silenced;
        }
        if (site.violated + site.undecided == 0) {
            report.satisfied += site.silenced == 0 ? 1 : 0;
            continue;
        }
        Finding finding;
        std::tie(finding.verdict, finding.detail) = Judge(site);
        if (site.hook->kind == HookKind::kAssertion) {
            DescribeAssertion(*llvm::cast<llvm::CallBase>(site.hook->site), tracer, finding);
        } else if (IsWindow(site.hook->kind)) {
            DescribeWindow(site, tracer, finding);
        }
        const auto verdict{finding.verdict};
        for (const auto& requirement : site.failed) {
            Raise(report, PropertyOf(requirement.first), verdict);
        }
        const bool is_assertion{site.hook->kind == HookKind::kAssertion};
        for (const auto& requirement : site.unknown) {
            const bool is_witness{requirement == std::pair{site.witness.clause, site.witness.slot}};
            const bool has_verdict{
                is_assertion || verdict == Verdict::kConditional || (is_witness && site.violated == 0)};
            Raise(report, PropertyOf(requirement.first), has_verdict ? verdict : Verdict::kUndecided);
        }
        auto [witness, path, assessment]{SelectPrimary(site, describer, consequences, finding.failures)};
        if (site.violated == 0 || verdict == Verdict::kConditional) {
            const bool is_certain{verdict > Verdict::kUndecided};
            assessment = is_certain ? std::move(assessment) : AssessOpen(verdict);
        }
        finding.severity = assessment.severity;
        finding.category = assessment.category;
        finding.reason = std::move(assessment.reason);
        finding.id = DiagnosticId(witness.clause, witness.slot);
        finding.property = PropertyOf(witness.clause);
        finding.event = EventName(site.hook->kind);
        finding.operation = describer.Operation(*site.hook);
        finding.clause = ClauseName(witness.clause);
        finding.slot = describer.State(witness.clause, witness.slot);
        finding.expected = describer.Value(witness.slot, witness.expected);
        finding.actual = describer.Value(witness.slot, witness.actual);
        finding.message = Explain(finding, *site.hook, witness.clause, report.kernel.role);
        finding.stack = StackOf(*site.hook->site);
        finding.kernel_frame = KernelFrame(finding.stack);
        finding.related = FindRelated(result, describer, *site.hook, witness.slot, finding.slot);
        if (site.hook->kind == HookKind::kExit && !finding.related.empty()) {
            finding.stack = finding.related.front().stack;
            finding.kernel_frame = finding.related.front().kernel_frame;
            finding.related.erase(finding.related.begin());
        }
        finding.path = std::move(path);
        finding.failed = describer.List(site.failed);
        finding.unknown = describer.List(site.unknown);
        report.findings.push_back(std::move(finding));
    }
    for (const auto& gap : result.gaps) {
        const auto [id, message, affects]{DescribeGap(gap.kind)};
        for (std::size_t property{0}; property < kProperties; ++property) {
            if (affects.at(property)) {
                Raise(report, static_cast<Property>(property), Verdict::kIncomplete);
            }
        }
        UncoveredCode code{id.str(), message.str(), StackOf(*gap.site), 0};
        code.kernel_frame = KernelFrame(code.stack);
        report.uncovered.push_back(std::move(code));
    }
    if (report.silenced != 0) {
        Raise(report, Property::kConfiguration, Verdict::kIncomplete);
    }
    report.unreached = result.hooks.size() - result.sites.size();
    report.cost.blocks = result.blocks;
    report.cost.transfers = result.transfers;
    report.cost.max_partitions = result.max_partitions;
    report.cost.joined_blocks = result.joined_blocks;
}

}  // namespace tt::lint::contract
