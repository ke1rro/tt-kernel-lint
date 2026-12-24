#include "soundness_solver_adapter.hpp"

#include <utility>

#include "reference_semantics.hpp"
#include "solver.hpp"

namespace tt::lint::soundness {
namespace {

reference::Rule RuleOf(const ttc::Clause clause) {
    switch (clause) {
        case ttc::Clause::kSeat: return reference::Rule::kSeat;
        case ttc::Clause::kLive: return reference::Rule::kLive;
        case ttc::Clause::kField: return reference::Rule::kField;
        case ttc::Clause::kSnapshot: return reference::Rule::kSnapshot;
        case ttc::Clause::kTeardown: return reference::Rule::kDuty;
        case ttc::Clause::kWindow: return reference::Rule::kWindow;
        case ttc::Clause::kBalance: return reference::Rule::kBalance;
        case ttc::Clause::kAssertion: return reference::Rule::kAssertion;
        case ttc::Clause::kOwner: return reference::Rule::kOwner;
    }
    return reference::Rule::kSeat;
}

std::string NameOf(const ttc::Clause clause, const ttc::Slot slot, const ttc::Names& names) {
    const auto rule{RuleOf(clause)};
    switch (slot.bank) {
        case ttc::Bank::kControl: break;
        case ttc::Bank::kOperand:
        case ttc::Bank::kSnapshot:
        case ttc::Bank::kRecord: return reference::NameFieldObligation(rule, names.Get(slot.field));
        case ttc::Bank::kWindow:
            return reference::NameWindowObligation(
                rule, slot.field / ttc::kWindowInstances, slot.field % ttc::kWindowInstances);
        case ttc::Bank::kRegister: return reference::NameRegisterObligation(slot.field);
    }
    if (rule == reference::Rule::kAssertion) {
        return reference::NameAssertion();
    }
    return slot.unit == ttc::kWindowUnit ? reference::NameWholeWindow(slot.field - ttc::kSomeInstance)
                                         : reference::NameUnitObligation(rule, slot.unit);
}

}  // namespace

std::vector<SiteVerdict> RunSolver(llvm::Function& function, const SolverSettings& settings) {
    ttc::Names names;
    ttc::SolverOptions options;
    options.partition_limit = settings.partition_limit;
    options.path_sensitive = settings.is_path_sensitive;
    options.distrust_unreported = settings.distrusts_unreported;
    const auto solved{ttc::Solve(function, names, options)};
    std::vector<SiteVerdict> verdicts;
    verdicts.reserve(solved.sites.size());
    for (const auto& site : solved.sites) {
        SiteVerdict verdict;
        verdict.site = site.hook->site;
        verdict.satisfied = site.satisfied;
        verdict.violated = site.violated;
        verdict.undecided = site.undecided;
        verdict.silenced = site.silenced;
        for (const auto& [clause, slot] : site.failed) {
            verdict.violated_obligations.insert(NameOf(clause, slot, names));
        }
        for (const auto& [clause, slot] : site.unknown) {
            verdict.open_obligations.insert(NameOf(clause, slot, names));
        }
        if (site.violated == 0 && site.undecided != 0 && site.witness.in_last_iteration) {
            verdict.violating_counter = site.witness.expected.symbol;
        }
        verdicts.push_back(std::move(verdict));
    }
    return verdicts;
}

llvm::StringRef MarkerNamespace() { return "ttc::lowered"; }

}  // namespace tt::lint::soundness
