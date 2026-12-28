#include "soundness_checker.hpp"

#include <algorithm>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <utility>

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/Instructions.h"

#include "reference_interpreter.hpp"
#include "reference_registers.hpp"

namespace tt::lint::soundness {
namespace {

using llvm::BasicBlock;
using llvm::Instruction;

constexpr unsigned kMaxWidth{64};

constexpr std::uint64_t Truncate(const std::uint64_t bits, const unsigned width) {
    return width < kMaxWidth ? bits & ((std::uint64_t{1} << width) - 1) : bits;
}

/** Numbers of each width that are likely to change the behaviour of one function. */
class Domains {
    std::map<unsigned, std::vector<std::uint64_t>> values_;
    std::set<std::uint64_t> constants_;

    [[nodiscard]] std::vector<std::uint64_t> Build(const unsigned width) const {
        std::vector<std::uint64_t> result;
        const auto add{[&](const std::uint64_t value) {
            if (const auto bits{Truncate(value, width)}; !llvm::is_contained(result, bits)) {
                result.push_back(bits);
            }
        }};
        for (const std::uint64_t small : {0U, 1U, 2U}) {
            add(small);
        }
        if (width == 1) {
            return result;
        }
        for (const auto constant : constants_) {
            add(constant);
            add(constant + 1);
            add(constant - 1);
        }
        add(std::uint64_t{1} << (width - 1));
        add(~std::uint64_t{0});
        for (unsigned narrow{8}; narrow < width; narrow *= 2) {
            for (const auto constant : constants_) {
                add((std::uint64_t{1} << narrow) + constant);
            }
        }
        return result;
    }

public:
    explicit Domains(const llvm::Function& function) {
        for (const auto& block : function) {
            for (const auto& instruction : block) {
                for (const auto& operand : instruction.operands()) {
                    const auto* const number{llvm::dyn_cast<llvm::ConstantInt>(operand.get())};
                    if (number != nullptr && number->getBitWidth() <= kMaxWidth) {
                        constants_.insert(number->getZExtValue());
                    }
                }
            }
        }
    }

    const std::vector<std::uint64_t>& Of(const unsigned width) {
        auto& values{values_[width]};
        if (values.empty()) {
            values = Build(width);
        }
        return values;
    }
};

class RecordedChoices : public reference::Choices {
    std::vector<std::uint64_t> made_;

protected:
    std::uint64_t Record(const std::uint64_t value) {
        made_.push_back(value);
        return value;
    }
    void Restart() { made_.clear(); }

public:
    [[nodiscard]] const std::vector<std::uint64_t>& made() const { return made_; }
};

class EnumeratedChoices final : public RecordedChoices {
    struct Digit {
        std::size_t value;
        std::size_t count;
    };

    Domains& domains_;
    std::vector<Digit> digits_;
    std::size_t position_{0};

    std::size_t Next(const std::size_t count) {
        if (position_ == digits_.size()) {
            digits_.push_back({0, count});
        }
        return digits_[position_++].value;
    }

public:
    explicit EnumeratedChoices(Domains& domains) : domains_(domains) {}

    std::uint64_t Value(const unsigned width) override {
        const auto& domain{domains_.Of(width)};
        return Record(domain[Next(domain.size())]);
    }
    unsigned Pick(const unsigned count) override { return static_cast<unsigned>(Record(Next(count))); }

    [[nodiscard]] bool Advance() {
        digits_.resize(position_);
        position_ = 0;
        Restart();
        while (!digits_.empty() && ++digits_.back().value == digits_.back().count) {
            digits_.pop_back();
        }
        return !digits_.empty();
    }
};

class RandomChoices final : public RecordedChoices {
    Domains& domains_;
    std::mt19937_64 random_;

public:
    RandomChoices(Domains& domains, const std::uint64_t seed) : domains_(domains), random_(seed) {}

    std::uint64_t Value(const unsigned width) override {
        constexpr unsigned kStyles{16};
        constexpr unsigned kLikelyStyles{11};
        constexpr unsigned kSmall{16};
        const auto style{random_() % kStyles};
        if (style < kLikelyStyles) {
            const auto& domain{domains_.Of(width)};
            return Record(domain[random_() % domain.size()]);
        }
        const auto bits{style + 1 == kStyles ? random_() : random_() % kSmall};
        return Record(Truncate(bits, width));
    }
    unsigned Pick(const unsigned count) override { return static_cast<unsigned>(Record(random_() % count)); }
    void Next() { Restart(); }
};

struct Claim {
    const Instruction* site{nullptr};
    const llvm::Loop* loop{nullptr};
    bool is_seen{false};
    bool is_violated{false};
};

class Comparison final : public reference::RunObserver {
    const reference::Interpreter& interpreter_;
    const std::set<const Instruction*>& undecoded_words_;
    std::set<std::string> reported_in_region_;
    llvm::DenseMap<const Instruction*, const SiteVerdict*> verdicts_;
    llvm::DenseMap<const Instruction*, const SiteVerdict*> register_verdicts_;
    std::vector<Claim>& claims_;
    std::vector<std::pair<DefectKind, std::pair<const Instruction*, std::string>>> found_;
    std::set<std::pair<const Instruction*, reference::Obligation>> mentioned_;
    std::size_t visits_{0};
    std::size_t violations_{0};

    void Add(const DefectKind kind, const Instruction& site, std::string obligation) {
        found_.push_back({kind, {&site, std::move(obligation)}});
    }

    void CheckViolation(const Instruction& site, const SiteVerdict& verdict, const reference::Obligation& obligation) {
        if (mentioned_.contains({&site, obligation})) {
            return;
        }
        if (verdict.satisfied + verdict.violated + verdict.undecided == 0) {
            Add(DefectKind::kWronglySilenced, site, interpreter_.Name(obligation));
            return;
        }
        const auto is_mentioned{[&](const std::string& name) {
            return verdict.violated_obligations.contains(name) || verdict.open_obligations.contains(name);
        }};
        const bool concerns_window{
            obligation.rule == reference::Rule::kWindow || obligation.rule == reference::Rule::kBalance};
        const auto name{interpreter_.Name(obligation)};
        if (is_mentioned(name) || (concerns_window && is_mentioned(reference::NameWholeWindow(obligation.group)))) {
            mentioned_.emplace(&site, obligation);
        } else {
            Add(DefectKind::kMissedViolation, site, name);
        }
    }

    [[nodiscard]] bool IsExcused(const Instruction& site, const reference::Obligation& obligation) const {
        if (obligation.rule == reference::Rule::kAddressMode) {
            return undecoded_words_.contains(&site);
        }
        return obligation.subject >= reference::kFirstDataRegister && !undecoded_words_.empty();
    }

    void CheckDefiniteUse(
        const Instruction& site,
        const SiteVerdict& verdict,
        const bool is_silent,
        const reference::RegisterFindings& found) {
        if (verdict.violated == 0 || verdict.satisfied + verdict.undecided + verdict.silenced != 0) {
            return;
        }
        std::set<std::string> names;
        for (const auto& obligation : llvm::concat<const reference::Obligation>(found.violated, found.unjudged)) {
            names.insert(interpreter_.Name(obligation));
        }
        const auto is_false{[&](const std::string& name) { return is_silent || !names.contains(name); }};
        const auto& claimed{verdict.violated_obligations};
        if (verdict.violated == 1 ? llvm::any_of(claimed, is_false) : llvm::all_of(claimed, is_false)) {
            Add(DefectKind::kFalseViolation, site, *llvm::find_if(claimed, is_false));
        }
    }

public:
    Comparison(const reference::Interpreter& interpreter, const SolverReport& report, std::vector<Claim>& claims) :
        interpreter_(interpreter), undecoded_words_(report.undecoded_words), claims_(claims) {
        for (const auto& verdict : report.sites) {
            (verdict.is_register_use ? register_verdicts_ : verdicts_)[verdict.site] = &verdict;
        }
    }

    void EnterRegion() override { reported_in_region_.clear(); }

    void UseRegisters(
        const Instruction& site, const bool is_silent, const reference::RegisterFindings& found) override {
        ++visits_;
        const auto* const verdict{register_verdicts_.lookup(&site)};
        if (verdict != nullptr) {
            CheckDefiniteUse(site, *verdict, is_silent, found);
        }
        if (is_silent) {
            return;
        }
        if (verdict != nullptr) {
            reported_in_region_.insert(verdict->violated_obligations.begin(), verdict->violated_obligations.end());
            reported_in_region_.insert(verdict->open_obligations.begin(), verdict->open_obligations.end());
        }
        violations_ += found.violated.size();
        for (const auto& obligation : llvm::concat<const reference::Obligation>(found.violated, found.undecided)) {
            if (!IsExcused(site, obligation) && !reported_in_region_.contains(interpreter_.Name(obligation))) {
                Add(DefectKind::kMissedViolation, site, interpreter_.Name(obligation));
            }
        }
    }

    void Visit(
        const Instruction& site, const bool is_silent, const llvm::ArrayRef<reference::Obligation> violated) override {
        ++visits_;
        const auto* const verdict{verdicts_.lookup(&site)};
        if (verdict == nullptr) {
            Add(DefectKind::kReachedButDead, site, "");
            return;
        }
        const bool is_definite{
            verdict->violated != 0 && verdict->satisfied + verdict->undecided + verdict->silenced == 0};
        if (is_definite && (is_silent || violated.empty())) {
            Add(DefectKind::kFalseViolation, site, *verdict->violated_obligations.begin());
        }
        for (auto& claim : claims_) {
            if (claim.site == &site) {
                claim.is_seen = true;
                claim.is_violated |= is_silent || !violated.empty();
            }
        }
        if (is_silent) {
            return;
        }
        violations_ += violated.size();
        for (const auto& obligation : violated) {
            CheckViolation(site, *verdict, obligation);
        }
    }

    void Enter(const BasicBlock& from, const BasicBlock& to) override {
        for (auto& claim : claims_) {
            const bool was_inside{claim.loop->contains(&from)};
            const bool is_inside{claim.loop->contains(&to)};
            if (is_inside && !was_inside) {
                claim.is_seen = false;
                claim.is_violated = false;
            } else if (was_inside && !is_inside && claim.is_seen && !claim.is_violated) {
                Add(DefectKind::kFalseLastIteration, *claim.site, "");
            }
        }
    }

    void Collect(
        const bool is_valid,
        const std::vector<std::uint64_t>& choices,
        std::map<std::pair<DefectKind, const Instruction*>, Defect>& defects,
        Coverage& coverage) {
        ++coverage.runs;
        if (is_valid) {
            coverage.visits += visits_;
            coverage.violations += violations_;
            for (auto& [kind, place] : found_) {
                auto& known{defects[{kind, place.first}]};
                if (known.site == nullptr || choices.size() < known.choices.size()) {
                    known = {kind, place.first, std::move(place.second), choices};
                }
            }
        } else {
            ++coverage.discarded_runs;
        }
        found_.clear();
        visits_ = 0;
        violations_ = 0;
        reported_in_region_.clear();
        for (auto& claim : claims_) {
            claim.is_seen = false;
            claim.is_violated = false;
        }
    }
};

const llvm::Loop* LoopOfCounter(const llvm::Value& counter, const Instruction& site, const llvm::LoopInfo& loops) {
    llvm::DenseSet<const llvm::Value*> seen;
    std::vector<const llvm::Value*> open{&counter};
    llvm::DenseSet<const BasicBlock*> headers;
    while (!open.empty()) {
        const auto* const value{llvm::dyn_cast<Instruction>(open.back())};
        open.pop_back();
        if (value == nullptr || !seen.insert(value).second) {
            continue;
        }
        if (llvm::isa<llvm::PHINode>(value) && loops.isLoopHeader(value->getParent())) {
            headers.insert(value->getParent());
            continue;
        }
        open.insert(open.end(), value->value_op_begin(), value->value_op_end());
    }
    for (const auto* loop{loops.getLoopFor(site.getParent())}; loop != nullptr; loop = loop->getParentLoop()) {
        if (headers.contains(loop->getHeader())) {
            return loop;
        }
    }
    return nullptr;
}

std::vector<Claim> ClaimsAboutLoops(const std::vector<SiteVerdict>& verdicts, const llvm::LoopInfo& loops) {
    std::vector<Claim> claims;
    for (const auto& verdict : verdicts) {
        const bool is_single{verdict.undecided == 1 && verdict.satisfied + verdict.silenced + verdict.violated == 0};
        if (verdict.violating_counter == nullptr || !is_single) {
            continue;
        }
        if (const auto* const loop{LoopOfCounter(*verdict.violating_counter, *verdict.site, loops)}) {
            claims.push_back({verdict.site, loop, false, false});
        }
    }
    return claims;
}

void CountVerdicts(const std::vector<SiteVerdict>& verdicts, Coverage& coverage) {
    for (const auto& verdict : verdicts) {
        if (verdict.undecided != 0 || (verdict.violated != 0 && verdict.satisfied != 0)) {
            ++coverage.open_sites;
        } else if (verdict.violated != 0) {
            ++coverage.definite_sites;
        } else if (verdict.satisfied == 0) {
            ++coverage.silenced_sites;
        } else {
            ++coverage.satisfied_sites;
        }
    }
}

}  // namespace

llvm::StringRef Describe(const DefectKind kind) {
    switch (kind) {
        case DefectKind::kReachedButDead: return "reached-but-dead";
        case DefectKind::kMissedViolation: return "missed-violation";
        case DefectKind::kWronglySilenced: return "wrongly-silenced";
        case DefectKind::kFalseViolation: return "false-violation";
        case DefectKind::kFalseLastIteration: return "false-last-iteration";
    }
    return "unknown";
}

Coverage& Coverage::operator+=(const Coverage& other) {
    runs += other.runs;
    discarded_runs += other.discarded_runs;
    visits += other.visits;
    violations += other.violations;
    satisfied_sites += other.satisfied_sites;
    definite_sites += other.definite_sites;
    open_sites += other.open_sites;
    silenced_sites += other.silenced_sites;
    last_iteration_claims += other.last_iteration_claims;
    exhaustive_functions += other.exhaustive_functions;
    return *this;
}

llvm::Expected<std::vector<Defect>> FindDefects(
    llvm::Function& function, const SolverSettings& solver, const ProbeSettings& probe, Coverage* const coverage) {
    auto interpreter{reference::Interpreter::Create(function, probe.tracks_data_registers)};
    if (!interpreter) {
        return interpreter.takeError();
    }
    const auto report{RunSolver(function, solver)};
    const llvm::DominatorTree dominators{function};
    const llvm::LoopInfo loops{dominators};
    auto claims{ClaimsAboutLoops(report.sites, loops)};
    Coverage covered;
    CountVerdicts(report.sites, covered);
    covered.last_iteration_claims = claims.size();

    Comparison comparison{*interpreter, report, claims};
    std::map<std::pair<DefectKind, const Instruction*>, Defect> defects;
    const auto execute{[&](RecordedChoices& choices) {
        const auto status{interpreter->Run(choices, comparison, probe.step_limit)};
        const bool is_valid{
            status == reference::RunStatus::kReturned ||
            (status == reference::RunStatus::kStepLimit && !interpreter->MayBecomeUndefined())};
        comparison.Collect(is_valid, choices.made(), defects, covered);
    }};

    Domains domains{function};
    EnumeratedChoices enumerated{domains};
    bool has_more{probe.exhaustive_runs != 0};
    for (std::size_t run{0}; run < probe.exhaustive_runs && has_more; ++run) {
        execute(enumerated);
        has_more = enumerated.Advance();
    }
    covered.exhaustive_functions = has_more ? 0 : 1;
    RandomChoices random{domains, probe.seed};
    for (std::size_t run{0}; run < probe.random_runs && (has_more || probe.exhaustive_runs == 0); ++run) {
        random.Next();
        execute(random);
    }
    if (coverage != nullptr) {
        *coverage += covered;
    }
    std::vector<Defect> result;
    result.reserve(defects.size());
    for (auto& [key, defect] : defects) {
        result.push_back(std::move(defect));
    }
    return result;
}

}  // namespace tt::lint::soundness
