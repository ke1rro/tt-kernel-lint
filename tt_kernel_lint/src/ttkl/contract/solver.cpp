#include "ttkl/contract/solver.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/ADT/SCCIterator.h"
#include "llvm/Analysis/AssumptionCache.h"
#include "llvm/Analysis/ConstantFolding.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/Analysis/ScalarEvolution.h"
#include "llvm/Analysis/ScalarEvolutionExpressions.h"
#include "llvm/Analysis/TargetLibraryInfo.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"

#include "ttkl/contract/register_scope.hpp"
#include "ttkl/contract/state_access.hpp"
#include "ttkl/contract/unreported_write.hpp"
#include "ttkl/contract/dest_reach.hpp"

namespace tt::lint::contract {
namespace {

using llvm::BasicBlock;
using llvm::CmpInst;
using llvm::Instruction;
using llvm::Value;
using Kind = AbstractValue::Kind;

constexpr unsigned kMaxExpressionDepth{12};
constexpr unsigned kNumberBits{32};
constexpr unsigned kMaxWeakenings{16};

using ConditionKey = std::tuple<CmpInst::Predicate, const Value*, const Value*>;

struct PathFacts {
    std::map<const Value*, AbstractValue> values;
    std::map<ConditionKey, bool> conditions;
    friend bool operator==(const PathFacts&, const PathFacts&) = default;

    void Kill(const Value* const value) {
        std::erase_if(values, [&](const auto& entry) { return entry.first == value || entry.second.symbol == value; });
        std::erase_if(conditions, [&](const auto& entry) {
            return std::get<1>(entry.first) == value || std::get<2>(entry.first) == value;
        });
    }
};

struct Partition {
    PropertyState property;
    PathFacts facts;
};

struct Step {
    const Value* redefined{nullptr};
    const Hook* hook{nullptr};
};

struct BlockStates {
    std::map<PropertyState, PathFacts> partitions;
    bool joined{false};
    unsigned weakenings{0};
};

std::string Describe(const llvm::DebugLoc& location) {
    if (!location) {
        return "unknown";
    }
    const auto path{location->getFilename()};
    return (path.substr(path.rfind('/') + 1) + ":" + llvm::Twine(location.getLine())).str();
}

class LoopNumbers {
    llvm::TargetLibraryInfoImpl library_;
    llvm::TargetLibraryInfo library_view_;
    llvm::AssumptionCache assumptions_;
    llvm::DominatorTree dominators_;
    llvm::LoopInfo loops_;
    mutable llvm::ScalarEvolution evolution_;

    [[nodiscard]] bool IsCurrentAt(const AbstractValue value, const Instruction& at) const {
        return IsCurrentAt(value.symbol, at);
    }

    [[nodiscard]] const llvm::SCEV* Expression(const AbstractValue value) const {
        return value.symbol != nullptr
                   ? evolution_.getSCEV(const_cast<Value*>(value.symbol))
                   : evolution_.getConstant(llvm::IntegerType::get(evolution_.getContext(), kNumberBits), value.bits);
    }

    [[nodiscard]] const llvm::SCEV* WidenUnsigned(const llvm::SCEV* const number, const unsigned width) const {
        return evolution_.getNoopOrZeroExtend(number, llvm::IntegerType::get(number->getType()->getContext(), width));
    }

public:
    explicit LoopNumbers(llvm::Function& function) :
        library_(llvm::Triple(function.getParent()->getTargetTriple())),
        library_view_(library_),
        assumptions_(function),
        dominators_(function),
        loops_(dominators_),
        evolution_(function, library_view_, assumptions_, dominators_, loops_) {}

    [[nodiscard]] bool IsCurrentAt(const Value* const value, const Instruction& at) const {
        const auto* const definition{llvm::dyn_cast_or_null<Instruction>(value)};
        return definition == nullptr || dominators_.dominates(definition, &at);
    }

    [[nodiscard]] Truth Less(const AbstractValue left, const AbstractValue right, const Instruction& at) const {
        const auto is_number{[](const AbstractValue value) {
            return value.symbol == nullptr || value.symbol->getType()->isIntegerTy();
        }};
        if (!is_number(left) || !is_number(right) || !IsCurrentAt(left, at) || !IsCurrentAt(right, at)) {
            return Truth::kUnknown;
        }
        const auto width{[](const AbstractValue value) {
            return value.symbol != nullptr ? value.symbol->getType()->getIntegerBitWidth() : kNumberBits;
        }};
        const unsigned common{std::max(width(left), width(right))};
        const auto* const a{WidenUnsigned(Expression(left), common)};
        const auto* const b{WidenUnsigned(Expression(right), common)};
        if (evolution_.isKnownPredicateAt(CmpInst::ICMP_ULT, a, b, &at)) {
            return Truth::kTrue;
        }
        return evolution_.isKnownPredicateAt(CmpInst::ICMP_UGE, a, b, &at) ? Truth::kFalse : Truth::kUnknown;
    }

    template <class Predicate>
    [[nodiscard]] bool ReachesInLastIteration(
        const AbstractValue left,
        const AbstractValue right,
        const CmpInst::Predicate relation,
        const Instruction& at,
        const Predicate& changes_window) const {
        if (!IsCurrentAt(left, at) || !IsCurrentAt(right, at)) {
            return false;
        }
        const auto* const recurrence{
            llvm::dyn_cast<llvm::SCEVAddRecExpr>(evolution_.getSCEV(const_cast<Value*>(left.symbol)))};
        if (recurrence == nullptr || right.kind == Kind::kUnknown || right.kind == Kind::kAtLeast) {
            return false;
        }
        const auto* const loop{recurrence->getLoop()};
        const auto* const exit{loop->getExitingBlock()};
        const auto* const count{evolution_.getBackedgeTakenCount(loop)};
        if (exit == nullptr || llvm::isa<llvm::SCEVCouldNotCompute>(count) ||
            !dominators_.dominates(at.getParent(), exit) || changes_window(*loop)) {
            return false;
        }
        const auto* const last{recurrence->evaluateAtIteration(count, evolution_)};
        const auto* const bound{Expression(right)};
        if (!bound->getType()->isIntegerTy()) {
            return false;
        }
        const unsigned common{std::max(last->getType()->getIntegerBitWidth(), bound->getType()->getIntegerBitWidth())};
        return evolution_.isKnownPredicateAt(relation, WidenUnsigned(last, common), WidenUnsigned(bound, common), &at);
    }
};

bool IsTrustedExternal(const llvm::Function* const callee) {
    constexpr std::array<llvm::StringLiteral, 2> kMemoryHelpers{
        "wzerorange", "_Z20l1_to_local_mem_copyPmS_11L1WordCount"};
    return callee != nullptr && callee->isDeclaration() &&
           (callee->getName().starts_with("__builtin_rvtt_") || llvm::is_contained(kMemoryHelpers, callee->getName()));
}

class SiteOracle final : public ComparisonOracle {
    const LoopNumbers& numbers_;
    const std::vector<Hook>& hooks_;
    const Hook& hook_;

    [[nodiscard]] bool ChangesWindow(const llvm::Loop& loop) const {
        return llvm::any_of(hooks_, [&](const Hook& hook) {
            switch (hook.kind) {
                case HookKind::kWindowOpen:
                case HookKind::kWindowClose:
                case HookKind::kWindowSet:
                case HookKind::kWindowDrop:
                case HookKind::kOpaque:
                case HookKind::kThreadInit: return loop.contains(hook.site);
                default: return false;
            }
        });
    }

public:
    SiteOracle(const LoopNumbers& numbers, const std::vector<Hook>& hooks, const Hook& hook) :
        numbers_(numbers), hooks_(hooks), hook_(hook) {}
    [[nodiscard]] Truth Less(const AbstractValue left, const AbstractValue right) const override {
        return numbers_.Less(left, right, *hook_.site);
    }
    [[nodiscard]] bool LeavesWindowInLastIteration(
        const AbstractValue number, const AbstractValue held) const override {
        const auto relation{hook_.kind == HookKind::kWindowCover ? CmpInst::ICMP_UGT : CmpInst::ICMP_UGE};
        return numbers_.ReachesInLastIteration(
            number, held, relation, *hook_.site, [&](const llvm::Loop& loop) { return ChangesWindow(loop); });
    }
};

struct TableLoad {
    const Value* index{nullptr};
    std::vector<std::uint32_t> values;
};

std::vector<std::uint32_t> PossibleNumbers(const Value& number) {
    constexpr std::size_t kMaxSources{32};
    llvm::SmallSetVector<const Value*, 8> sources;
    sources.insert(&number);
    llvm::SmallSetVector<std::uint32_t, 8> result;
    for (std::size_t next{0}; next < sources.size(); ++next) {
        const auto* const source{sources[next]};
        if (const auto* const constant{llvm::dyn_cast<llvm::ConstantInt>(source)};
            constant != nullptr && constant->getValue().getActiveBits() <= kNumberBits) {
            result.insert(static_cast<std::uint32_t>(constant->getZExtValue()));
        } else if (llvm::isa<llvm::PHINode, llvm::ZExtInst>(source)) {
            const auto operands{llvm::cast<Instruction>(source)->operand_values()};
            sources.insert(operands.begin(), operands.end());
        } else if (const auto* const select{llvm::dyn_cast<llvm::SelectInst>(source)}) {
            sources.insert(select->getTrueValue());
            sources.insert(select->getFalseValue());
        } else {
            return {};
        }
        if (sources.size() > kMaxSources) {
            return {};
        }
    }
    return {result.begin(), result.end()};
}

std::vector<std::uint32_t> PossibleNumbers(const TableLoad& load) {
    std::vector<std::uint32_t> result;
    for (const auto index : PossibleNumbers(*load.index)) {
        if (index >= load.values.size()) {
            return load.values;
        }
        result.push_back(load.values[index]);
    }
    return result.empty() ? load.values : result;
}

std::optional<TableLoad> DescribeTableLoad(const llvm::LoadInst& load) {
    const auto* const place{llvm::dyn_cast<llvm::GEPOperator>(load.getPointerOperand())};
    const auto* const table{
        place != nullptr ? llvm::dyn_cast<llvm::GlobalVariable>(place->getPointerOperand()) : nullptr};
    if (load.isVolatile() || table == nullptr || !table->isConstant() || !table->hasDefinitiveInitializer()) {
        return std::nullopt;
    }
    const auto* const data{llvm::dyn_cast<llvm::ConstantDataArray>(table->getInitializer())};
    if (data == nullptr || !data->getElementType()->isIntegerTy() || data->getElementType() != load.getType() ||
        load.getType()->getIntegerBitWidth() > kNumberBits || place->getNumIndices() != 2 ||
        place->getSourceElementType() != data->getType() || !llvm::isa<llvm::ConstantInt>(place->idx_begin()->get()) ||
        !llvm::cast<llvm::ConstantInt>(place->idx_begin()->get())->isZero()) {
        return std::nullopt;
    }
    TableLoad result{std::next(place->idx_begin())->get(), {}};
    result.values.reserve(data->getNumElements());
    for (unsigned element{0}; element < data->getNumElements(); ++element) {
        result.values.push_back(static_cast<std::uint32_t>(data->getElementAsInteger(element)));
    }
    return result;
}

class Solver {
    llvm::Function& function_;
    const RegisterMap& registers_;
    const SolverOptions& options_;
    const llvm::DataLayout& layout_;
    LoopNumbers numbers_;
    SolverResult result_;
    llvm::DenseMap<const BasicBlock*, std::vector<Step>> steps_;
    llvm::DenseMap<const BasicBlock*, BlockStates> states_;
    llvm::DenseMap<const BasicBlock*, unsigned> order_;
    llvm::DenseMap<const BasicBlock*, unsigned> cycle_;
    std::map<std::pair<unsigned, const BasicBlock*>, std::set<PropertyState>> pending_;
    std::map<const Hook*, SiteReport> reports_;
    std::set<CoverageGap> gap_index_;
    llvm::DenseMap<const Value*, TableLoad> tables_;
    llvm::DenseMap<const Value*, std::vector<std::uint32_t>> possible_numbers_;
    llvm::DenseSet<const Instruction*> scoped_undescribed_;
    bool recording_{false};

    [[nodiscard]] bool IsRepeated(const BasicBlock* const block) const { return cycle_.contains(block); }

    [[nodiscard]] AbstractValue Evaluate(
        const Value* const value, const PathFacts& facts, const unsigned depth = 0) const {
        if (const auto* const number{llvm::dyn_cast<llvm::ConstantInt>(value)}) {
            return number->getValue().getActiveBits() <= kNumberBits
                       ? AbstractValue::Constant(static_cast<std::uint32_t>(number->getZExtValue()))
                       : AbstractValue::Symbol(value);
        }
        if (llvm::isa<llvm::UndefValue>(value)) {
            return AbstractValue::Unknown();
        }
        if (const auto known{facts.values.find(value)}; known != facts.values.end()) {
            return known->second;
        }
        if (depth == kMaxExpressionDepth) {
            return AbstractValue::Symbol(value);
        }
        const auto operand{[&](const Instruction& instruction, const unsigned index) {
            return Evaluate(instruction.getOperand(index), facts, depth + 1);
        }};
        if (const auto* const freeze{llvm::dyn_cast<llvm::FreezeInst>(value)}) {
            return operand(*freeze, 0);
        }
        if (const auto* const select{llvm::dyn_cast<llvm::SelectInst>(value)}) {
            const auto condition{Decide(select->getCondition(), facts, depth + 1)};
            if (condition) {
                return operand(*select, *condition ? 1 : 2);
            }
            const auto left{operand(*select, 1)};
            return left == operand(*select, 2) ? left : AbstractValue::Symbol(value);
        }
        if (const auto* const compare{llvm::dyn_cast<llvm::ICmpInst>(value)}) {
            const auto condition{Decide(compare, facts, depth + 1)};
            return condition ? AbstractValue::Constant(*condition ? 1 : 0) : AbstractValue::Symbol(value);
        }
        if (const auto* const extension{llvm::dyn_cast<llvm::ZExtInst>(value)}) {
            return operand(*extension, 0);
        }
        if (const auto table{tables_.find(value)}; table != tables_.end()) {
            const auto& [index, values]{table->second};
            if (const auto& possible{possible_numbers_.find(value)->second}; llvm::all_equal(possible)) {
                return AbstractValue::Constant(possible.front());
            }
            const auto position{Evaluate(index, facts, depth + 1)};
            return position.kind == Kind::kConstant && position.bits < values.size()
                       ? AbstractValue::Constant(values[position.bits])
                       : AbstractValue::Symbol(value);
        }
        if (llvm::isa<llvm::BinaryOperator, llvm::TruncInst, llvm::SExtInst>(value)) {
            const auto& instruction{llvm::cast<Instruction>(*value)};
            llvm::SmallVector<llvm::Constant*, 2> constants;
            for (const auto& use : instruction.operands()) {
                const auto known{Evaluate(use.get(), facts, depth + 1)};
                if (known.kind != Kind::kConstant || use->getType()->getIntegerBitWidth() > kNumberBits) {
                    return AbstractValue::Symbol(value);
                }
                constants.push_back(
                    llvm::ConstantInt::get(
                        use->getContext(), llvm::APInt(use->getType()->getIntegerBitWidth(), known.bits, false, true)));
            }
            const auto* const folded{llvm::dyn_cast_or_null<llvm::ConstantInt>(
                llvm::ConstantFoldInstOperands(const_cast<Instruction*>(&instruction), constants, layout_))};
            if (folded != nullptr) {
                return Evaluate(folded, facts, depth + 1);
            }
        }
        return AbstractValue::Symbol(value);
    }

    [[nodiscard]] std::optional<bool> OutcomeForEveryNumber(
        const CmpInst::Predicate predicate,
        const AbstractValue& number,
        const AbstractValue& constant,
        const unsigned width) const {
        if (number.kind != Kind::kSymbol || constant.kind != Kind::kConstant) {
            return std::nullopt;
        }
        const auto possible{possible_numbers_.find(number.symbol)};
        if (possible == possible_numbers_.end()) {
            return std::nullopt;
        }
        const llvm::APInt bound{width, constant.bits, false, true};
        const auto outcome{[&](const std::uint32_t bits) {
            return llvm::ICmpInst::compare(llvm::APInt(width, bits, false, true), bound, predicate);
        }};
        const bool first{outcome(possible->second.front())};
        return llvm::all_of(possible->second, [&](const std::uint32_t bits) { return outcome(bits) == first; })
                   ? std::optional{first}
                   : std::nullopt;
    }

    static std::pair<ConditionKey, bool> Normalize(const llvm::ICmpInst& compare) {
        auto predicate{compare.getPredicate()};
        const Value* left{compare.getOperand(0)};
        const Value* right{compare.getOperand(1)};
        if (std::less<const Value*>{}(right, left)) {
            std::swap(left, right);
            predicate = CmpInst::getSwappedPredicate(predicate);
        }
        const auto inverse{CmpInst::getInversePredicate(predicate)};
        const bool keeps{predicate < inverse};
        return {{keeps ? predicate : inverse, left, right}, keeps};
    }

    [[nodiscard]] std::optional<bool> Decide(
        const Value* const condition, const PathFacts& facts, const unsigned depth = 0) const {
        if (const auto* const number{llvm::dyn_cast<llvm::ConstantInt>(condition)}) {
            return !number->isZero();
        }
        if (const auto known{facts.values.find(condition)};
            known != facts.values.end() && known->second.kind == Kind::kConstant) {
            return known->second.bits != 0;
        }
        if (depth >= kMaxExpressionDepth) {
            return std::nullopt;
        }
        if (const auto* const compare{llvm::dyn_cast<llvm::ICmpInst>(condition)}) {
            const auto [key, polarity]{Normalize(*compare)};
            if (const auto known{facts.conditions.find(key)}; known != facts.conditions.end()) {
                return known->second == polarity;
            }
            const auto* const type{compare->getOperand(0)->getType()};
            if (!type->isIntegerTy() || type->getIntegerBitWidth() > kNumberBits) {
                return std::nullopt;
            }
            const auto left{Evaluate(compare->getOperand(0), facts, depth + 1)};
            const auto right{Evaluate(compare->getOperand(1), facts, depth + 1)};
            const unsigned width{type->getIntegerBitWidth()};
            if (left.kind == Kind::kConstant && right.kind == Kind::kConstant) {
                return llvm::ICmpInst::compare(
                    llvm::APInt(width, left.bits, false, true),
                    llvm::APInt(width, right.bits, false, true),
                    compare->getPredicate());
            }
            if (left.kind == Kind::kSymbol && left == right) {
                return CmpInst::isTrueWhenEqual(compare->getPredicate());
            }
            const auto outcome{OutcomeForEveryNumber(compare->getPredicate(), left, right, width)};
            return outcome ? outcome : OutcomeForEveryNumber(compare->getSwappedPredicate(), right, left, width);
        }
        const auto* const logic{llvm::dyn_cast<llvm::BinaryOperator>(condition)};
        if (logic != nullptr && logic->getType()->isIntegerTy(1)) {
            const auto left{Decide(logic->getOperand(0), facts, depth + 1)};
            const auto right{Decide(logic->getOperand(1), facts, depth + 1)};
            if (logic->getOpcode() == Instruction::Xor && left && right) {
                return *left != *right;
            }
            if (logic->getOpcode() == Instruction::And) {
                if ((left && !*left) || (right && !*right)) {
                    return false;
                }
                return left && right ? std::optional{true} : std::nullopt;
            }
            if (logic->getOpcode() == Instruction::Or) {
                if ((left && *left) || (right && *right)) {
                    return true;
                }
                return left && right ? std::optional{false} : std::nullopt;
            }
        }
        if (const auto* const select{llvm::dyn_cast<llvm::SelectInst>(condition)}) {
            if (const auto chosen{Decide(select->getCondition(), facts, depth + 1)}) {
                return Decide(select->getOperand(*chosen ? 1 : 2), facts, depth + 1);
            }
        }
        return std::nullopt;
    }

    void Bind(const Value* const value, const std::uint32_t bits, Partition& partition) const {
        if (llvm::isa<llvm::Constant>(value)) {
            return;
        }
        const auto constant{AbstractValue::Constant(bits)};
        const auto symbol{Evaluate(value, partition.facts)};
        partition.facts.values[value] = constant;
        if (symbol.kind == Kind::kSymbol) {
            partition.facts.values[symbol.symbol] = constant;
            partition.property.Substitute(symbol.symbol, constant);
        }
    }

    static void Remember(const llvm::ICmpInst& compare, const bool outcome, PathFacts& facts) {
        const auto [key, polarity]{Normalize(compare)};
        facts.conditions[key] = outcome == polarity;
    }

    bool Assume(const Value* const condition, const bool outcome, Partition& partition) const {
        const auto* const compare{llvm::dyn_cast<llvm::ICmpInst>(condition)};
        if (const auto known{Decide(condition, partition.facts)}) {
            if (compare != nullptr && *known == outcome) {
                Remember(*compare, outcome, partition.facts);
            }
            return *known == outcome;
        }
        if (compare != nullptr) {
            Remember(*compare, outcome, partition.facts);
            const bool equal{
                (compare->getPredicate() == CmpInst::ICMP_EQ && outcome) ||
                (compare->getPredicate() == CmpInst::ICMP_NE && !outcome)};
            if (equal && compare->getOperand(0)->getType()->isIntegerTy()) {
                const auto left{Evaluate(compare->getOperand(0), partition.facts)};
                const auto right{Evaluate(compare->getOperand(1), partition.facts)};
                if (right.kind == Kind::kConstant) {
                    Bind(compare->getOperand(0), right.bits, partition);
                } else if (left.kind == Kind::kConstant) {
                    Bind(compare->getOperand(1), left.bits, partition);
                }
            }
            return true;
        }
        const Value* left{nullptr};
        const Value* right{nullptr};
        bool conjunction{false};
        if (const auto* const logic{llvm::dyn_cast<llvm::BinaryOperator>(condition)}) {
            left = logic->getOperand(0);
            right = logic->getOperand(1);
            if (logic->getOpcode() == Instruction::Xor && llvm::isa<llvm::ConstantInt>(right)) {
                return Assume(left, outcome != llvm::cast<llvm::ConstantInt>(right)->isOne(), partition);
            }
            conjunction = logic->getOpcode() == Instruction::And;
            if (!conjunction && logic->getOpcode() != Instruction::Or) {
                left = nullptr;
            }
        } else if (const auto* const select{llvm::dyn_cast<llvm::SelectInst>(condition)}) {
            const auto* const on_true{llvm::dyn_cast<llvm::ConstantInt>(select->getTrueValue())};
            const auto* const on_false{llvm::dyn_cast<llvm::ConstantInt>(select->getFalseValue())};
            if (on_false != nullptr && on_false->isZero()) {
                left = select->getCondition();
                right = select->getTrueValue();
                conjunction = true;
            } else if (on_true != nullptr && on_true->isOne()) {
                left = select->getCondition();
                right = select->getFalseValue();
            }
        }
        partition.facts.values[condition] = AbstractValue::Constant(outcome ? 1 : 0);
        if (left != nullptr && outcome == conjunction) {
            return Assume(left, outcome, partition) && Assume(right, outcome, partition);
        }
        return true;
    }

    static const llvm::BinaryOperator* SmallMask(const Value* value) {
        constexpr unsigned kMaxMaskBits{2};
        for (unsigned depth{0}; depth < kMaxExpressionDepth; ++depth) {
            const auto* const instruction{llvm::dyn_cast<Instruction>(value)};
            if (instruction == nullptr || !llvm::isa<llvm::BinaryOperator, llvm::CastInst>(instruction)) {
                return nullptr;
            }
            const auto* const operation{llvm::dyn_cast<llvm::BinaryOperator>(instruction)};
            const auto* const constant{
                operation != nullptr ? llvm::dyn_cast<llvm::ConstantInt>(operation->getOperand(1)) : nullptr};
            if (operation != nullptr && constant == nullptr) {
                return nullptr;
            }
            if (operation != nullptr && operation->getOpcode() == Instruction::And &&
                constant->getBitWidth() <= kNumberBits && constant->getValue().popcount() <= kMaxMaskBits) {
                return operation;
            }
            value = instruction->getOperand(0);
        }
        return nullptr;
    }

    std::vector<Partition> SplitOnIndex(const Hook& hook, Partition partition) const {
        if (!options_.path_sensitive || !IsWindow(hook.kind)) {
            return {std::move(partition)};
        }
        const auto index{Evaluate(hook.numbers.front(), partition.facts)};
        const auto* const masked{SmallMask(index.kind == Kind::kSymbol ? index.symbol : hook.numbers.front())};
        if (masked == nullptr) {
            return {std::move(partition)};
        }
        if (const auto known{Evaluate(masked, partition.facts)}; known.kind == Kind::kConstant) {
            Bind(masked, known.bits, partition);
            return {std::move(partition)};
        }
        const auto mask{
            static_cast<std::uint32_t>(llvm::cast<llvm::ConstantInt>(masked->getOperand(1))->getZExtValue())};
        std::vector<Partition> result;
        for (std::uint32_t bits{mask};; bits = (bits - 1) & mask) {
            auto split{partition};
            Bind(masked, bits, split);
            if (IsFeasible(split.facts, *hook.site)) {
                result.push_back(std::move(split));
            }
            if (bits == 0) {
                return result;
            }
        }
    }

    [[nodiscard]] std::optional<bool> OutcomeOf(
        const ConditionKey& key, const PathFacts& facts, const Instruction& at) const {
        const auto& [predicate, left, right]{key};
        const auto* const type{left->getType()};
        if (!type->isIntegerTy() || type->getIntegerBitWidth() > kNumberBits || !numbers_.IsCurrentAt(left, at) ||
            !numbers_.IsCurrentAt(right, at)) {
            return std::nullopt;
        }
        const auto left_value{Evaluate(left, facts)};
        const auto right_value{Evaluate(right, facts)};
        if (left_value.kind != Kind::kConstant || right_value.kind != Kind::kConstant) {
            return std::nullopt;
        }
        const unsigned width{type->getIntegerBitWidth()};
        return llvm::ICmpInst::compare(
            llvm::APInt(width, left_value.bits, false, true),
            llvm::APInt(width, right_value.bits, false, true),
            predicate);
    }

    [[nodiscard]] bool IsFeasible(const PathFacts& facts, const Instruction& at) const {
        return llvm::all_of(facts.conditions, [&](const auto& entry) {
            return OutcomeOf(entry.first, facts, at).value_or(entry.second) == entry.second;
        });
    }

    [[nodiscard]] bool Implies(
        const PathFacts& facts, const std::pair<const ConditionKey, bool>& condition, const Instruction& at) const {
        const auto known{facts.conditions.find(condition.first)};
        return known != facts.conditions.end() ? known->second == condition.second
                                               : OutcomeOf(condition.first, facts, at) == condition.second;
    }

    bool KeepCommonFacts(PathFacts& facts, const PathFacts& other, const Instruction& at) const {
        std::map<ConditionKey, bool> implied;
        for (const auto& condition : other.conditions) {
            if (!facts.conditions.contains(condition.first) && Implies(facts, condition, at)) {
                implied.insert(condition);
            }
        }
        const auto lost_conditions{
            std::erase_if(facts.conditions, [&](const auto& condition) { return !Implies(other, condition, at); })};
        const auto lost_values{std::erase_if(facts.values, [&](const auto& entry) {
            const auto position{other.values.find(entry.first)};
            return position == other.values.end() || position->second != entry.second;
        })};
        facts.conditions.merge(implied);
        return lost_conditions + lost_values != 0;
    }

    static const llvm::SelectInst* SelectBehind(const Value* value) {
        for (unsigned depth{0}; depth < kMaxExpressionDepth; ++depth) {
            if (const auto* const select{llvm::dyn_cast<llvm::SelectInst>(value)}) {
                return select;
            }
            const auto* const cast{llvm::dyn_cast<llvm::CastInst>(value)};
            if (cast == nullptr) {
                return nullptr;
            }
            value = cast->getOperand(0);
        }
        return nullptr;
    }

    static std::vector<const Value*> Operands(const Hook& hook) {
        auto result{hook.numbers};
        for (const auto& argument : hook.arguments) {
            result.push_back(argument.value);
        }
        return result;
    }

    std::vector<Partition> SplitOnSelects(const Hook& hook, Partition partition) const {
        if (!options_.path_sensitive) {
            return {std::move(partition)};
        }
        for (const auto* const operand : Operands(hook)) {
            if (const auto* const choice{SelectBehind(operand)}) {
                if (const auto known{Decide(choice->getCondition(), partition.facts)}) {
                    Assume(choice->getCondition(), *known, partition);
                }
            }
            const auto value{Evaluate(operand, partition.facts)};
            const auto* const select{value.kind == Kind::kSymbol ? SelectBehind(value.symbol) : nullptr};
            if (select == nullptr || Decide(select->getCondition(), partition.facts)) {
                continue;
            }
            std::vector<Partition> result;
            for (const bool outcome : {true, false}) {
                auto split{partition};
                if (Assume(select->getCondition(), outcome, split)) {
                    for (auto& refined : SplitOnSelects(hook, std::move(split))) {
                        result.push_back(std::move(refined));
                    }
                }
            }
            return result;
        }
        return {std::move(partition)};
    }

    [[nodiscard]] std::vector<std::string> DescribePath(const PathFacts& facts) const {
        std::vector<std::string> result;
        const auto is_number{[&](const Value* const value) {
            const auto position{facts.values.find(value)};
            return llvm::isa<llvm::Constant>(value) ||
                   (position != facts.values.end() && position->second.kind == Kind::kConstant);
        }};
        for (const auto& [key, outcome] : facts.conditions) {
            const auto& [predicate, left, right]{key};
            const auto shown{outcome ? predicate : CmpInst::getInversePredicate(predicate)};
            if (shown != CmpInst::ICMP_EQ && is_number(left) && is_number(right)) {
                continue;
            }
            const auto name{[](const Value* const value) -> std::string {
                if (const auto* const number{llvm::dyn_cast<llvm::ConstantInt>(value)}) {
                    return std::to_string(number->getSExtValue());
                }
                const auto* const instruction{llvm::dyn_cast<Instruction>(value)};
                return instruction != nullptr ? "value@" + Describe(instruction->getDebugLoc()) : "value";
            }};
            const auto describe{[&](const Value* const first, const auto relation, const Value* const second) {
                return name(first) + " " + CmpInst::getPredicateName(relation).str() + " " + name(second);
            }};
            result.push_back(
                std::max(describe(left, shown, right), describe(right, CmpInst::getSwappedPredicate(shown), left)));
        }
        llvm::sort(result);
        result.erase(std::unique(result.begin(), result.end()), result.end());
        return result;
    }

    void OfferWitness(
        SiteReport& report, const Requirement& requirement, const PathFacts& facts, const bool is_first) const {
        auto path{DescribePath(facts)};
        using Rank = std::tuple<bool, std::size_t, const std::vector<std::string>&, Clause, const Slot&>;
        const auto rank{[](const Requirement& candidate, const std::vector<std::string>& conditions) -> Rank {
            return {!candidate.in_last_iteration, conditions.size(), conditions, candidate.clause, candidate.slot};
        }};
        if (is_first || rank(requirement, path) < rank(report.witness, report.path)) {
            report.witness = requirement;
            report.path = std::move(path);
        }
    }

    void AddFailure(SiteReport& report, const Requirement& requirement, const PathFacts& facts) const {
        auto known{llvm::find_if(report.failures, [&](const Failure& failure) {
            const auto& other{failure.requirement};
            return other.clause == requirement.clause && other.slot == requirement.slot &&
                   other.expected == requirement.expected && other.actual == requirement.actual;
        })};
        auto path{DescribePath(facts)};
        if (known == report.failures.end()) {
            report.failures.push_back({requirement, 1, std::move(path)});
            return;
        }
        ++known->states;
        if (std::pair{path.size(), std::cref(path).get()} < std::pair{known->path.size(), known->path}) {
            known->path = std::move(path);
        }
    }

    void AddGap(const CoverageGap::Kind kind, const Instruction& site) {
        const CoverageGap gap{kind, &site};
        if (gap_index_.insert(gap).second) {
            result_.gaps.push_back(gap);
        }
    }

    static bool MayHaveConfiguration(const PropertyState& property) {
        return property.unknown_groups != 0 ||
               llvm::any_of(property.slots, [](const auto& entry) { return entry.first.unit < kExecutionUnits; });
    }

    void RecordGap(const Hook& hook, const PropertyState& before) {
        using GapKind = CoverageGap::Kind;
        switch (hook.kind) {
            case HookKind::kOpaque: AddGap(GapKind::kOpaqueCall, *hook.site); return;
            case HookKind::kWindowUnstated: AddGap(GapKind::kUnstatedBufferUse, *hook.site); return;
            case HookKind::kUnsupported:
                if (!scoped_undescribed_.contains(hook.site)) {
                    AddGap(GapKind::kNoContract, *hook.site);
                }
                return;
            case HookKind::kWrite:
                if (hook.clobber.is_unresolved) {
                    AddGap(GapKind::kUndecodedWrite, *hook.site);
                } else if (
                    hook.clobber.is_uncovered && (hook.clobber.is_outside_startup || MayHaveConfiguration(before))) {
                    AddGap(GapKind::kUncoveredWrite, *hook.site);
                }
                return;
            case HookKind::kSilentPush:
                if (before.silent == kMaxSilentDepth) {
                    AddGap(GapKind::kUnbalancedSilentZone, *hook.site);
                }
                return;
            case HookKind::kSilentPop:
                if (before.silent == 0) {
                    AddGap(GapKind::kUnbalancedSilentZone, *hook.site);
                }
                return;
            default: return;
        }
    }

    void Record(const Hook& hook, const Partition& before, const std::vector<Requirement>& requirements) {
        RecordGap(hook, before.property);
        auto& report{reports_[&hook]};
        report.hook = &hook;
        const bool holds{llvm::all_of(
            requirements, [](const Requirement& requirement) { return requirement.truth == Truth::kTrue; })};
        if (before.property.silent != 0 && !holds) {
            ++report.silenced;
            return;
        }
        const Requirement* failed{nullptr};
        const Requirement* open{nullptr};
        for (const auto& requirement : requirements) {
            if (requirement.truth == Truth::kFalse) {
                report.failed.emplace(requirement.clause, requirement.slot);
                AddFailure(report, requirement, before.facts);
                failed = failed == nullptr ? &requirement : failed;
            } else if (requirement.truth == Truth::kUnknown) {
                report.unknown.emplace(requirement.clause, requirement.slot);
                open = open == nullptr || requirement.in_last_iteration ? &requirement : open;
            }
        }
        if (failed != nullptr) {
            const bool is_first{report.violated++ == 0};
            OfferWitness(report, *failed, before.facts, is_first);
        } else if (open != nullptr) {
            for (const auto& number : {open->expected, open->actual}) {
                if (number.kind == Kind::kSymbol) {
                    report.compared_values.insert(number.symbol);
                }
                report.compares_known_numbers &= number.kind != Kind::kUnknown && number.kind != Kind::kAtLeast;
            }
            const bool is_first{report.undecided++ == 0};
            if (report.violated == 0) {
                OfferWitness(report, *open, before.facts, is_first);
            }
        } else {
            ++report.satisfied;
        }
    }

    void Redefine(const Value* const value, Partition& partition) const {
        partition.facts.Kill(value);
        partition.property.Substitute(value, AbstractValue::Unknown());
    }

    Partition ApplyStep(const Hook& hook, Partition partition) {
        std::vector<AbstractValue> values;
        for (const auto* const operand : Operands(hook)) {
            values.push_back(Evaluate(operand, partition.facts));
        }
        std::vector<Requirement> requirements;
        const auto before{recording_ ? std::optional{partition} : std::nullopt};
        const SiteOracle oracle{numbers_, result_.hooks, hook};
        ApplyHook(hook, values, oracle, partition.property, recording_ ? &requirements : nullptr);
        if (recording_) {
            Record(hook, *before, requirements);
        }
        return partition;
    }

    std::vector<Partition> RunBlock(const BasicBlock& block, Partition entry) {
        ++result_.transfers;
        std::vector<Partition> current;
        current.push_back(std::move(entry));
        for (const auto& step : steps_.find(&block)->second) {
            if (step.redefined != nullptr) {
                for (auto& partition : current) {
                    Redefine(step.redefined, partition);
                }
                continue;
            }
            std::vector<Partition> next;
            for (auto& partition : current) {
                for (auto& chosen : SplitOnSelects(*step.hook, std::move(partition))) {
                    for (auto& refined : SplitOnIndex(*step.hook, std::move(chosen))) {
                        next.push_back(ApplyStep(*step.hook, std::move(refined)));
                    }
                }
            }
            current = Compact(std::move(next), *step.hook->site);
        }
        return current;
    }

    std::vector<Partition> Compact(std::vector<Partition> partitions, const Instruction& at) {
        if (partitions.size() < 2) {
            return partitions;
        }
        std::map<PropertyState, PathFacts> merged;
        for (auto& partition : partitions) {
            const auto [position, inserted]{merged.try_emplace(std::move(partition.property), partition.facts)};
            if (!inserted) {
                KeepCommonFacts(position->second, partition.facts, at);
            }
        }
        if (merged.size() > options_.partition_limit) {
            ++result_.joined_blocks;
            merged = JoinBySilentDepth(merged, at);
        }
        std::vector<Partition> result;
        result.reserve(merged.size());
        for (auto& [property, facts] : merged) {
            result.push_back({property, std::move(facts)});
        }
        return result;
    }

    void EnterSuccessor(const BasicBlock& from, const BasicBlock& to, Partition partition) {
        std::vector<std::pair<const llvm::PHINode*, AbstractValue>> bindings;
        for (const auto& phi : to.phis()) {
            const auto* const incoming{phi.getIncomingValueForBlock(&from)};
            bindings.emplace_back(&phi, Evaluate(incoming, partition.facts));
        }
        for (const auto& [phi, value] : bindings) {
            Redefine(phi, partition);
        }
        for (const auto& [phi, value] : bindings) {
            const auto* const definition{llvm::dyn_cast_or_null<Instruction>(value.symbol)};
            const bool may_change{
                value.kind == Kind::kSymbol && definition != nullptr && IsRepeated(definition->getParent())};
            if (phi->getType()->isIntegerTy() && phi->getType()->getIntegerBitWidth() <= kNumberBits && !may_change) {
                partition.facts.values[phi] = value;
            }
        }
        Insert(to, partition);
    }

    [[nodiscard]] std::map<PropertyState, PathFacts> JoinBySilentDepth(
        const std::map<PropertyState, PathFacts>& partitions, const Instruction& at) const {
        std::map<std::uint8_t, Partition> joined;
        for (const auto& [property, facts] : partitions) {
            const auto [position, inserted]{joined.try_emplace(property.silent, property, facts)};
            if (!inserted) {
                position->second.property.Join(property);
                KeepCommonFacts(position->second.facts, facts, at);
            }
        }
        std::map<PropertyState, PathFacts> result;
        for (auto& [depth, partition] : joined) {
            result.emplace(std::move(partition.property), std::move(partition.facts));
        }
        return result;
    }

    void InsertJoined(const BasicBlock& block, BlockStates& states, const Partition& partition) {
        const auto same{llvm::find_if(
            states.partitions, [&](const auto& entry) { return entry.first.silent == partition.property.silent; })};
        if (same == states.partitions.end()) {
            const auto position{states.partitions.emplace(partition.property, partition.facts).first};
            Schedule(block, position->first);
            return;
        }
        auto node{states.partitions.extract(same)};
        auto property{node.key()};
        property.Join(partition.property);
        const bool changed{property != node.key()};
        if (changed && ++states.weakenings > kMaxWeakenings) {
            property.Widen();
        }
        node.key() = std::move(property);
        const bool weaker{KeepCommonFacts(node.mapped(), partition.facts, *block.getFirstNonPHIIt())};
        const auto position{states.partitions.insert(std::move(node)).position};
        if (changed || weaker) {
            Schedule(block, position->first);
        }
    }

    void Insert(const BasicBlock& block, const Partition& partition) {
        auto& states{states_[&block]};
        if (!options_.path_sensitive) {
            states.joined = true;
        }
        if (states.joined) {
            InsertJoined(block, states, partition);
            return;
        }
        const auto [position, inserted]{states.partitions.try_emplace(partition.property, partition.facts)};
        const auto& start{*block.getFirstNonPHIIt()};
        if (inserted || KeepCommonFacts(position->second, partition.facts, start)) {
            Schedule(block, position->first);
        }
        if (states.partitions.size() > options_.partition_limit) {
            states.joined = true;
            ++result_.joined_blocks;
            states.partitions = JoinBySilentDepth(states.partitions, start);
            for (const auto& [property, facts] : states.partitions) {
                Schedule(block, property);
            }
        }
        result_.max_partitions = std::max(result_.max_partitions, states.partitions.size());
    }

    void Schedule(const BasicBlock& block, const PropertyState& property) {
        pending_[{order_.lookup(&block), &block}].insert(property);
    }

    void Leave(const BasicBlock& block, const Partition& partition) {
        const auto* const terminator{block.getTerminator()};
        if (const auto* const branch{llvm::dyn_cast<llvm::BranchInst>(terminator)};
            branch != nullptr && branch->isConditional()) {
            for (const bool outcome : {true, false}) {
                auto next{partition};
                if (Assume(branch->getCondition(), outcome, next)) {
                    EnterSuccessor(block, *branch->getSuccessor(outcome ? 0 : 1), std::move(next));
                }
            }
            return;
        }
        if (const auto* const choice{llvm::dyn_cast<llvm::SwitchInst>(terminator)}) {
            const auto known{Evaluate(choice->getCondition(), partition.facts)};
            bool matched{false};
            for (const auto& option : choice->cases()) {
                const auto value{Evaluate(option.getCaseValue(), partition.facts)};
                const bool is_known{known.kind == Kind::kConstant && known == value};
                if (known.kind == Kind::kConstant && !is_known) {
                    continue;
                }
                matched |= is_known;
                auto next{partition};
                if (value.kind == Kind::kConstant) {
                    Bind(choice->getCondition(), value.bits, next);
                }
                EnterSuccessor(block, *option.getCaseSuccessor(), std::move(next));
            }
            if (!matched) {
                EnterSuccessor(block, *choice->getDefaultDest(), partition);
            }
            return;
        }
        for (const auto* const successor : llvm::successors(&block)) {
            EnterSuccessor(block, *successor, partition);
        }
    }

    [[nodiscard]] const BasicBlock* FindEndlessBlock() const {
        llvm::DenseSet<const BasicBlock*> ending;
        llvm::SmallVector<const BasicBlock*> work;
        bool returns{false};
        for (const auto& block : function_) {
            if (llvm::succ_empty(&block)) {
                work.push_back(&block);
                returns |= llvm::isa<llvm::ReturnInst>(block.getTerminator()) && states_.contains(&block);
            }
        }
        while (returns && !work.empty()) {
            const auto* const block{work.pop_back_val()};
            if (ending.insert(block).second) {
                llvm::append_range(work, llvm::predecessors(block));
            }
        }
        const auto endless{llvm::find_if(
            function_, [&](const BasicBlock& block) { return states_.contains(&block) && !ending.contains(&block); })};
        return endless == function_.end() ? nullptr : &*endless;
    }

    void FindCycles() {
        unsigned id{0};
        for (auto component{llvm::scc_begin(&function_)}; !component.isAtEnd(); ++component) {
            if (component.hasCycle()) {
                ++id;
                for (const auto* const block : *component) {
                    cycle_[block] = id;
                }
            }
        }
    }

    void RecordPossibleNumbers(const Instruction& number) {
        if (!number.getType()->isIntegerTy() || number.getType()->getIntegerBitWidth() > kNumberBits) {
            return;
        }
        if (auto possible{PossibleNumbers(number)}; !possible.empty()) {
            possible_numbers_.try_emplace(&number, std::move(possible));
        }
    }

    void BuildSteps(Names& names) {
        std::vector<UnitFields> native_units;
        std::vector<std::uint32_t> open_operations;
        for (auto& block : function_) {
            for (auto& instruction : block) {
                if (const auto* const load{llvm::dyn_cast<llvm::LoadInst>(&instruction)}) {
                    if (auto table{DescribeTableLoad(*load)}) {
                        possible_numbers_.try_emplace(load, PossibleNumbers(*table));
                        tables_.try_emplace(load, std::move(*table));
                    }
                    continue;
                }
                if (llvm::isa<llvm::PHINode, llvm::SelectInst>(instruction)) {
                    RecordPossibleNumbers(instruction);
                    continue;
                }
                const auto* const call{llvm::dyn_cast<llvm::CallBase>(&instruction)};
                if (call == nullptr || call->isInlineAsm() || llvm::isa<llvm::IntrinsicInst>(call)) {
                    continue;
                }
                if (auto hook{DecodeHook(*call, names)}) {
                    if (hook->kind == HookKind::kThreadInit) {
                        native_units = hook->units;
                    }
                    if (hook->may_stay_open && !llvm::is_contained(open_operations, hook->operation)) {
                        open_operations.push_back(hook->operation);
                    }
                    result_.hooks.push_back(std::move(*hook));
                } else if (const auto* const callee{call->getCalledFunction()};
                           !call->onlyReadsMemory() && !call->onlyAccessesArgMemory() && !IsTrustedExternal(callee)) {
                    Hook opaque;
                    opaque.kind = HookKind::kOpaque;
                    opaque.site = call;
                    result_.hooks.push_back(std::move(opaque));
                }
            }
            if (llvm::isa<llvm::ReturnInst>(block.getTerminator())) {
                Hook leave;
                leave.kind = HookKind::kExit;
                leave.site = block.getTerminator();
                result_.hooks.push_back(std::move(leave));
            }
        }
        if (native_units.empty()) {
            for (std::uint8_t unit{0}; unit < kExecutionUnits; ++unit) {
                native_units.push_back({unit, {}});
            }
        }
        AddHardwareEffects(names);
        llvm::DenseMap<const Instruction*, llvm::SmallVector<const Hook*, 1>> hooks;
        for (auto& hook : result_.hooks) {
            if (hook.units.empty()) {
                hook.units = native_units;
            }
            if (hook.kind == HookKind::kExit) {
                hook.open_operations = open_operations;
            }
            hooks[hook.site].push_back(&hook);
        }
        const auto relevant{RelevantValues()};
        for (const auto& block : function_) {
            auto& steps{steps_[&block]};
            for (const auto& instruction : block) {
                if (const auto position{hooks.find(&instruction)}; position != hooks.end()) {
                    for (const auto* const hook : position->second) {
                        steps.push_back({nullptr, hook});
                    }
                }
                if (IsRepeated(&block) && !llvm::isa<llvm::PHINode>(instruction) && relevant.contains(&instruction)) {
                    steps.push_back({&instruction, nullptr});
                }
            }
        }
    }

    void AddHardwareEffects(const Names& names) {
        const auto accesses{CollectAccesses(function_, options_.architecture)};
        AddReachedTiles(function_, accesses, result_.hooks);
        const auto ignores_stale_data{[&](const std::uint32_t owner) {
            const auto operation{OperationOfOwner(names.Get(owner))};
            return operation && registers_.ignores_stale_data.contains(*operation);
        }};
        auto scopes{
            ResolveOperationScopes(function_, result_.hooks, accesses, options_.architecture, ignores_stale_data)};
        AddUnreportedWrites(accesses, scopes, registers_, names, result_.hooks);
        scoped_undescribed_ = std::move(scopes.scoped_undescribed);
        for (const auto* const read : scopes.unscoped_reads) {
            AddGap(CoverageGap::Kind::kUnscopedRegisterRead, *read);
        }
        for (const auto* const assembly : accesses.unknown_assembly) {
            AddGap(CoverageGap::Kind::kUnknownAssembly, *assembly);
        }
        for (const auto* const store : accesses.untraced_stores) {
            AddGap(CoverageGap::Kind::kUntracedStore, *store);
        }
    }

    [[nodiscard]] llvm::DenseSet<const Value*> RelevantValues() const {
        llvm::DenseSet<const Value*> relevant;
        std::vector<const Value*> queue;
        const auto add{[&](const Value* const value) {
            if (llvm::isa<Instruction>(value) && relevant.insert(value).second) {
                queue.push_back(value);
            }
        }};
        for (const auto& hook : result_.hooks) {
            for (const auto* const operand : Operands(hook)) {
                add(operand);
            }
        }
        for (const auto& block : function_) {
            if (const auto* const branch{llvm::dyn_cast<llvm::BranchInst>(block.getTerminator())};
                branch != nullptr && branch->isConditional()) {
                add(branch->getCondition());
            } else if (const auto* const choice{llvm::dyn_cast<llvm::SwitchInst>(block.getTerminator())}) {
                add(choice->getCondition());
            }
        }
        while (!queue.empty()) {
            const auto* const instruction{llvm::cast<Instruction>(queue.back())};
            queue.pop_back();
            for (const auto& operand : instruction->operands()) {
                add(operand.get());
            }
        }
        return relevant;
    }

public:
    Solver(llvm::Function& function, const RegisterMap& registers, const SolverOptions& options) :
        function_(function),
        registers_(registers),
        options_(options),
        layout_(function.getParent()->getDataLayout()),
        numbers_(function) {}

    SolverResult Run(Names& names) {
        FindCycles();
        BuildSteps(names);
        unsigned position{0};
        for (const auto* const block : llvm::ReversePostOrderTraversal<const llvm::Function*>(&function_)) {
            order_[block] = position++;
        }
        result_.blocks = position;
        Insert(function_.getEntryBlock(), {});
        while (!pending_.empty()) {
            auto& [key, properties]{*pending_.begin()};
            const auto* const block{key.second};
            const auto property{*properties.begin()};
            properties.erase(properties.begin());
            if (properties.empty()) {
                pending_.erase(pending_.begin());
            }
            const auto& partitions{states_[block].partitions};
            const auto found{partitions.find(property)};
            if (found == partitions.end()) {
                continue;
            }
            for (const auto& next : RunBlock(*block, {found->first, found->second})) {
                Leave(*block, next);
            }
        }
        recording_ = true;
        for (const auto& block : function_) {
            if (const auto found{states_.find(&block)}; found != states_.end()) {
                const auto partitions{found->second.partitions};
                for (const auto& [property, facts] : partitions) {
                    RunBlock(block, {property, facts});
                }
            }
        }
        for (const auto& hook : result_.hooks) {
            if (const auto found{reports_.find(&hook)}; found != reports_.end()) {
                result_.sites.push_back(found->second);
            }
        }
        if (const auto* const end{FindEndlessBlock()}) {
            AddGap(CoverageGap::Kind::kEndlessKernel, *end->getTerminator());
        }
        return std::move(result_);
    }
};

}  // namespace

SolverResult Solve(llvm::Function& function, const RegisterMap& registers, Names& names, const SolverOptions& options) {
    return Solver{function, registers, options}.Run(names);
}

}  // namespace tt::lint::contract
