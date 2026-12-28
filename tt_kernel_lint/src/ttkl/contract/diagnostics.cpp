#include "ttkl/contract/diagnostics.hpp"

#include <array>
#include <utility>

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

namespace tt::lint::contract {
namespace {

constexpr auto kRules{std::to_array<Rule>({
    {"missing-startup",
     "An operation runs before the thread is configured.",
     "Call compute_kernel_hw_startup first in kernel_main."},
    {"operation-not-initialized",
     "A unit is initialized for another operation, or for none.",
     "Call the init function of the operation after the last init of another operation."},
    {"operation-uninitialized",
     "An operation runs after its uninit function.",
     "Call the init function again, or move the uninit function behind the last use."},
    {"operation-parameter",
     "An operation runs with another parameter than its init function got.",
     "Pass the same arguments to the init function and to the operation."},
    {"operand-configuration",
     "A unit is configured for another data format, tile shape, mask or mode than the operation needs.",
     "Reconfigure the unit for the buffer that the operation uses, for example with reconfig_data_format."},
    {"stale-operand-configuration",
     "The configuration of an operand changed after the init function that depends on it.",
     "Reconfigure the data format before the init function, or call the init function again."},
    {"missing-uninit",
     "An operation that changes a mode of the unit is not undone in time.",
     "Call the uninit function of the earlier operation before the next init function."},
    {"window-exceeded",
     "A tile is used that the thread does not hold.",
     "Wait for, reserve or acquire enough tiles before the use."},
    {"window-balance",
     "Tiles or sections are not given back exactly once.",
     "Match every wait, reserve and acquire with one pop, push or release of the same size on every path."},
    {"library-assertion",
     "The condition of an LLK_ASSERT of the library is false.",
     "Read the condition of the assertion and change the arguments or the configuration."},
    {"shared-register-owner",
     "Another operation loaded an SFPU register that the operation relies on.",
     "Call the init function of the operation again after the other one."},
    {"address-mode",
     "An address mode has other content than the operation needs.",
     "Call the init function of the operation before its first use."},
    {"opaque-call",
     "A call cannot be inlined, so nothing is known after it.",
     "Call the function directly instead of through a pointer."},
    {"no-contract",
     "The library has no contract for this function.",
     "Add a contract, see CONTRACT_DEVELOPER_GUIDE.md."},
    {"unstated-buffer-use",
     "No contract says which tiles of a buffer the function uses.",
     "Add a contract, see CONTRACT_DEVELOPER_GUIDE.md."},
    {"uncovered-write",
     "An instruction writes configuration that no contract describes.",
     "Add the register to the contracts, see CONTRACT_DEVELOPER_GUIDE.md."},
    {"undecoded-instruction",
     "An instruction or address is not known at compile time.",
     "Check whether it depends on a runtime argument."},
    {"unscoped-register-read",
     "SFPU code outside every known operation reads a shared register.",
     "Add its functions to a group of operations, see CONTRACT_DEVELOPER_GUIDE.md."},
    {"unknown-assembly", "The effect of inline assembly is not known.", "Use the instruction macros of the library."},
    {"untraced-store",
     "A volatile store goes to an address that is not known.",
     "Check how the address is computed. It may be a configuration register."},
    {"unbalanced-silent-zone",
     "Zones in which the library hides its checks are not balanced.",
     "Report it to the authors of the library."},
    {"endless-kernel",
     "No path reaches the end of the kernel, so what it leaves open is not checked.",
     "Check a variant of the kernel whose loop ends."},
})};

}  // namespace

std::string_view SeverityName(const Severity severity) {
    switch (severity) {
        case Severity::kRemark: return "remark";
        case Severity::kWarning: return "warning";
        case Severity::kError: return "error";
    }
    return "unknown";
}

std::string_view CategoryName(const Category category) {
    switch (category) {
        case Category::kProtocol: return "protocol";
        case Category::kApiContract: return "api-contract";
        case Category::kUnverifiedValue: return "unverified-value";
        case Category::kNumerical: return "numerical";
        case Category::kInputDependent: return "input-dependent";
        case Category::kAnalysisLimit: return "analysis-limit";
    }
    return "unknown";
}

std::span<const Rule> AllRules() { return kRules; }

const Rule* FindRule(const llvm::StringRef id) {
    const auto* const found{llvm::find_if(kRules, [&](const Rule& rule) { return id == llvm::StringRef{rule.id}; })};
    return found != kRules.end() ? found : nullptr;
}

llvm::Expected<RuleFilter> RuleFilter::Parse(const llvm::StringRef globs) {
    RuleFilter result;
    llvm::SmallVector<llvm::StringRef, 4> parts;
    globs.split(parts, ',', -1, false);
    for (auto part : parts) {
        part = part.trim();
        const bool includes{!part.consume_front("-")};
        auto pattern{llvm::GlobPattern::create(part)};
        if (!pattern) {
            return pattern.takeError();
        }
        if (llvm::none_of(kRules, [&](const Rule& rule) { return pattern->match(rule.id); })) {
            return llvm::createStringError(
                llvm::inconvertibleErrorCode(), "no rule matches '%s', see --list-checks", part.str().c_str());
        }
        result.matches_by_default_ |= result.entries_.empty() && !includes;
        result.entries_.push_back({std::move(*pattern), includes});
    }
    return result;
}

RuleFilter RuleFilter::All() {
    RuleFilter result;
    result.matches_by_default_ = true;
    return result;
}

bool RuleFilter::Matches(const llvm::StringRef id) const {
    for (const auto& entry : llvm::reverse(entries_)) {
        if (entry.pattern.match(id)) {
            return entry.includes;
        }
    }
    return matches_by_default_;
}

Severity DiagnosticPolicy::Apply(const llvm::StringRef id, const Severity severity) const {
    return severity == Severity::kWarning && warnings_as_errors.Matches(id) ? Severity::kError : severity;
}

}  // namespace tt::lint::contract
