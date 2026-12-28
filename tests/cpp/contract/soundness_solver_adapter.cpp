#include "soundness_solver_adapter.hpp"

#include <utility>

#include "llvm/ADT/STLExtras.h"

#include "ttkl/contract/hook.hpp"
#include "ttkl/contract/solver.hpp"

#include "reference_registers.hpp"
#include "reference_semantics.hpp"

namespace tt::lint::soundness {
namespace {

reference::Rule RuleOf(const contract::Clause clause) {
    switch (clause) {
        case contract::Clause::kSeat: return reference::Rule::kSeat;
        case contract::Clause::kLive: return reference::Rule::kLive;
        case contract::Clause::kField: return reference::Rule::kField;
        case contract::Clause::kSnapshot: return reference::Rule::kSnapshot;
        case contract::Clause::kTeardown: return reference::Rule::kDuty;
        case contract::Clause::kWindow: return reference::Rule::kWindow;
        case contract::Clause::kBalance: return reference::Rule::kBalance;
        case contract::Clause::kAssertion: return reference::Rule::kAssertion;
        case contract::Clause::kOwner: return reference::Rule::kOwner;
        case contract::Clause::kAddressMode: return reference::Rule::kAddressMode;
        case contract::Clause::kStartup: return reference::Rule::kStartup;
    }
    return reference::Rule::kSeat;
}

std::string NameOf(const contract::Clause clause, const contract::Slot slot, const contract::Names& names) {
    const auto rule{RuleOf(clause)};
    if (rule == reference::Rule::kAssertion) {
        return reference::NameAssertion();
    }
    if (rule == reference::Rule::kStartup) {
        return reference::NameUnitObligation(rule, slot.unit);
    }
    if (rule == reference::Rule::kAddressMode) {
        return reference::NameAddressModeObligation(slot.field - contract::kFirstAddressMode);
    }
    switch (slot.bank) {
        case contract::Bank::kControl: break;
        case contract::Bank::kOperand:
        case contract::Bank::kSnapshot:
        case contract::Bank::kRecord: return reference::NameFieldObligation(rule, names.Get(slot.field));
        case contract::Bank::kWindow:
            return reference::NameWindowObligation(
                rule, slot.field / contract::kWindowInstances, slot.field % contract::kWindowInstances);
        case contract::Bank::kRegister:
        case contract::Bank::kRegisterContent: return reference::NameRegisterObligation(slot.field);
    }
    return slot.unit == contract::kThreadUnit ? reference::NameWholeWindow(slot.field)
                                              : reference::NameUnitObligation(rule, slot.unit);
}

}  // namespace

bool TracksDataRegisters() {
    constexpr contract::RegisterSet kDataRegisters{
        ((contract::RegisterSet{1} << reference::kDataRegisterCount) - 1) << reference::kFirstDataRegister};
    return (contract::kAllSharedRegisters & kDataRegisters) == kDataRegisters;
}

SolverReport RunSolver(llvm::Function& function, const SolverSettings& settings) {
    contract::Names names;
    contract::SolverOptions options;
    options.partition_limit = settings.partition_limit;
    options.path_sensitive = settings.is_path_sensitive;
    constexpr std::uint32_t kIndependentWord{56};
    contract::RegisterMap registers;
    registers.independent.push_back({contract::StateSpace::kThreadConfig, kIndependentWord, ~0U});
    const auto solved{contract::Solve(function, registers, names, options)};
    SolverReport report;
    using GapKind = contract::CoverageGap::Kind;
    for (const auto& gap : solved.gaps) {
        if (gap.kind == GapKind::kUndecodedWrite) {
            report.undecoded_words.insert(gap.site);
        }
    }
    report.uncovered_writes = llvm::count_if(
        solved.gaps, [](const contract::CoverageGap& gap) { return gap.kind == GapKind::kUncoveredWrite; });
    report.sites.reserve(solved.sites.size());
    for (const auto& site : solved.sites) {
        SiteVerdict verdict;
        verdict.is_register_use = site.hook->kind == contract::HookKind::kRegisterUse;
        if (verdict.is_register_use && site.hook->registers.Reads() == 0) {
            continue;
        }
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
        report.sites.push_back(std::move(verdict));
    }
    return report;
}

}  // namespace tt::lint::soundness
