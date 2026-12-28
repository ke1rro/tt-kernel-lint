#include "reference_interpreter.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <set>
#include <utility>

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/Support/raw_ostream.h"

#include "reference_registers.hpp"

namespace tt::lint::reference {
namespace {

using llvm::APInt;
using llvm::Instruction;

constexpr unsigned kMaxWidth{64};
constexpr unsigned kAddressShift{32};
constexpr std::uint64_t kInstructionBuffer{0xffe40000U};
constexpr std::uint64_t kMacroOperationTemplate{0xffb80000U};
constexpr unsigned kWordBytes{4};

struct Value {
    std::uint64_t bits{0};
    bool is_poison{false};
};

enum class Action : std::uint8_t {
    kBinary,
    kCompare,
    kSelect,
    kCast,
    kFreeze,
    kOffset,
    kLoad,
    kChoose,
    kIntrinsic,
    kAssume,
    kEvent,
    kUnknownCall,
    kCompiledCode,
    kIssueWord,
    kStoreTemplate
};

struct Step {
    Action action{Action::kChoose};
    unsigned operation{0};
    unsigned width{0};
    unsigned result_width{0};
    std::optional<unsigned> result;
    llvm::SmallVector<unsigned, 3> operands;
    unsigned detail{0};
    std::uint64_t offset{0};
    llvm::SmallVector<std::int64_t, 1> scales;
    llvm::SmallVector<unsigned, 1> widths;
    llvm::SmallVector<unsigned, 1> reports;
    const Instruction* source{nullptr};
};

struct Edge {
    unsigned target{0};
    const llvm::BasicBlock* from{nullptr};
    const llvm::BasicBlock* to{nullptr};
    std::vector<std::pair<unsigned, unsigned>> copies;
};

struct Block {
    std::vector<Step> steps;
    std::vector<Edge> edges;
    std::optional<unsigned> selector;
    std::map<std::uint64_t, unsigned> cases;
    const Instruction* terminator{nullptr};
};

std::optional<APInt> Divide(const unsigned opcode, const APInt& left, const APInt& right) {
    const bool is_signed{opcode == Instruction::SDiv || opcode == Instruction::SRem};
    if (right.isZero() || (is_signed && left.isMinSignedValue() && right.isAllOnes())) {
        return std::nullopt;
    }
    switch (opcode) {
        case Instruction::UDiv: return left.udiv(right);
        case Instruction::URem: return left.urem(right);
        case Instruction::SDiv: return left.sdiv(right);
        default: return left.srem(right);
    }
}

struct Flags {
    bool no_unsigned_wrap{false};
    bool no_signed_wrap{false};
    bool is_exact{false};
    bool is_disjoint{false};
};

Flags FlagsOf(const Instruction& instruction) {
    Flags flags;
    if (const auto* const wrapping{llvm::dyn_cast<llvm::OverflowingBinaryOperator>(&instruction)}) {
        flags.no_unsigned_wrap = wrapping->hasNoUnsignedWrap();
        flags.no_signed_wrap = wrapping->hasNoSignedWrap();
    }
    if (const auto* const exact{llvm::dyn_cast<llvm::PossiblyExactOperator>(&instruction)}) {
        flags.is_exact = exact->isExact();
    }
    if (const auto* const disjoint{llvm::dyn_cast<llvm::PossiblyDisjointInst>(&instruction)}) {
        flags.is_disjoint = disjoint->isDisjoint();
    }
    return flags;
}

Value Shift(const unsigned opcode, const APInt& left, const APInt& right, const Flags flags) {
    if (right.uge(left.getBitWidth())) {
        return {0, true};
    }
    const auto amount{static_cast<unsigned>(right.getZExtValue())};
    if (opcode == Instruction::Shl) {
        bool wraps_unsigned{false};
        bool wraps_signed{false};
        (void)left.ushl_ov(amount, wraps_unsigned);
        (void)left.sshl_ov(amount, wraps_signed);
        return {
            left.shl(amount).getZExtValue(),
            (flags.no_unsigned_wrap && wraps_unsigned) || (flags.no_signed_wrap && wraps_signed)};
    }
    const bool loses_bits{left.countr_zero() < amount && !left.isZero()};
    const auto shifted{opcode == Instruction::LShr ? left.lshr(amount) : left.ashr(amount)};
    return {shifted.getZExtValue(), flags.is_exact && loses_bits};
}

Value Combine(const unsigned opcode, const APInt& left, const APInt& right, const Flags flags) {
    bool wraps_unsigned{false};
    bool wraps_signed{false};
    APInt result{left};
    switch (opcode) {
        case Instruction::Add:
            result = left.uadd_ov(right, wraps_unsigned);
            (void)left.sadd_ov(right, wraps_signed);
            break;
        case Instruction::Sub:
            result = left.usub_ov(right, wraps_unsigned);
            (void)left.ssub_ov(right, wraps_signed);
            break;
        case Instruction::Mul:
            (void)left.umul_ov(right, wraps_unsigned);
            (void)left.smul_ov(right, wraps_signed);
            result = left * right;
            break;
        case Instruction::And: result &= right; break;
        case Instruction::Or: result |= right; break;
        case Instruction::Xor: result ^= right; break;
        default: return Shift(opcode, left, right, flags);
    }
    const bool is_poison{
        (flags.no_unsigned_wrap && wraps_unsigned) || (flags.no_signed_wrap && wraps_signed) ||
        (flags.is_disjoint && left.intersects(right))};
    return {result.getZExtValue(), is_poison};
}

bool IsDivision(const unsigned opcode) {
    return opcode == Instruction::UDiv || opcode == Instruction::SDiv || opcode == Instruction::URem ||
           opcode == Instruction::SRem;
}

std::optional<APInt> EvaluateIntrinsic(const llvm::Intrinsic::ID id, const llvm::ArrayRef<APInt> operands) {
    const auto& first{operands[0]};
    switch (id) {
        case llvm::Intrinsic::umin: return llvm::APIntOps::umin(first, operands[1]);
        case llvm::Intrinsic::umax: return llvm::APIntOps::umax(first, operands[1]);
        case llvm::Intrinsic::smin: return llvm::APIntOps::smin(first, operands[1]);
        case llvm::Intrinsic::smax: return llvm::APIntOps::smax(first, operands[1]);
        case llvm::Intrinsic::uadd_sat: return first.uadd_sat(operands[1]);
        case llvm::Intrinsic::usub_sat: return first.usub_sat(operands[1]);
        case llvm::Intrinsic::sadd_sat: return first.sadd_sat(operands[1]);
        case llvm::Intrinsic::ssub_sat: return first.ssub_sat(operands[1]);
        case llvm::Intrinsic::ctpop: return APInt{first.getBitWidth(), first.popcount()};
        case llvm::Intrinsic::bswap: return first.byteSwap();
        case llvm::Intrinsic::bitreverse: return first.reverseBits();
        case llvm::Intrinsic::fshl:
        case llvm::Intrinsic::fshr: {
            const unsigned width{first.getBitWidth()};
            const auto amount{static_cast<unsigned>(operands[2].urem(width))};
            if (amount == 0) {
                return id == llvm::Intrinsic::fshl ? first : operands[1];
            }
            const unsigned left{id == llvm::Intrinsic::fshl ? amount : width - amount};
            return first.shl(left) | operands[1].lshr(width - left);
        }
        case llvm::Intrinsic::abs:
            return operands[1].isOne() && first.isMinSignedValue() ? std::nullopt : std::optional{first.abs()};
        case llvm::Intrinsic::ctlz:
        case llvm::Intrinsic::cttz:
            if (first.isZero() && operands[1].isOne()) {
                return std::nullopt;
            }
            return APInt{first.getBitWidth(), id == llvm::Intrinsic::ctlz ? first.countl_zero() : first.countr_zero()};
        default: return std::nullopt;
    }
}

bool IsSupportedIntrinsic(const llvm::Intrinsic::ID id) {
    constexpr auto kSupported{std::to_array<llvm::Intrinsic::ID>(
        {llvm::Intrinsic::umin,
         llvm::Intrinsic::umax,
         llvm::Intrinsic::smin,
         llvm::Intrinsic::smax,
         llvm::Intrinsic::uadd_sat,
         llvm::Intrinsic::usub_sat,
         llvm::Intrinsic::sadd_sat,
         llvm::Intrinsic::ssub_sat,
         llvm::Intrinsic::ctpop,
         llvm::Intrinsic::bswap,
         llvm::Intrinsic::bitreverse,
         llvm::Intrinsic::fshl,
         llvm::Intrinsic::fshr,
         llvm::Intrinsic::abs,
         llvm::Intrinsic::ctlz,
         llvm::Intrinsic::cttz})};
    return llvm::is_contained(kSupported, id);
}

constexpr bool WritesThreadConfiguration(const std::uint32_t word) { return word >> 24U == 0xb2; }

constexpr std::pair<std::uint32_t, std::uint32_t> SplitConfigurationWord(const std::uint32_t word) {
    return {(word >> 16U) & 0xffU, word & 0xffffU};
}

constexpr bool ProgramsMacroOperation(const std::uint32_t word) { return word >> 24U == 0x03; }

bool CanProducePoison(const Instruction& instruction) {
    if (llvm::isa<llvm::GetElementPtrInst>(instruction)) {
        return false;
    }
    const auto* const compare{llvm::dyn_cast<llvm::ICmpInst>(&instruction)};
    return instruction.hasPoisonGeneratingFlags() || instruction.isShift() ||
           (compare != nullptr && compare->hasSameSign());
}

}  // namespace

struct Program {
    const llvm::Function* function{nullptr};
    Vocabulary vocabulary;
    std::vector<Event> events;
    std::vector<Block> blocks;
    std::vector<Value> initial_values;
    std::vector<unsigned> argument_widths;
    std::vector<std::string> tables;
    std::vector<std::uint32_t> likely_values;
    LoadPlan loads;
    bool may_become_undefined{false};
};

struct RunMemory {
    struct Scope {
        std::uint32_t operation{0};
        unsigned nested{0};
    };

    ProtocolState state;
    RegisterMachine registers;
    std::vector<Value> values;
    std::vector<Value> copied;
    std::optional<Scope> scope;
    std::vector<Obligation> violated;
    RegisterFindings found;
    std::vector<std::uint32_t> arguments;

    RunMemory(const Program& program, const bool tracks_data_registers) :
        state(program.vocabulary, program.likely_values), registers(tracks_data_registers, program.loads) {}
};

namespace {

struct OpenScope {
    LoadPlan::Operation operation;
    unsigned nested{0};
    ConstantLoads constants;
};

void AddLoads(const Step& step, const Program& program, OpenScope& scope, LoadPlan& plan) {
    if (step.action == Action::kEvent) {
        const auto& event{program.events[step.detail]};
        if (event.kind == EventKind::kEnterOperation) {
            scope.operation ? void(++scope.nested) : void(scope.operation = event.owner);
        } else if (event.kind == EventKind::kLeaveOperation) {
            scope.nested != 0 ? void(--scope.nested) : scope.operation.reset();
        }
    } else if (step.action == Action::kUnknownCall) {
        plan.AddUnknownCall(scope.operation);
        scope.constants.Forget();
    } else if (step.action == Action::kCompiledCode) {
        scope.constants.Forget();
    } else if (step.action == Action::kStoreTemplate) {
        const auto* const stored{llvm::cast<llvm::StoreInst>(step.source)->getValueOperand()};
        const auto* const constant{llvm::dyn_cast<llvm::ConstantInt>(stored)};
        constant == nullptr
            ? plan.AddUnknownTemplate(scope.operation)
            : ConstantLoads::StoreTemplate(static_cast<std::uint32_t>(constant->getZExtValue()), scope.operation, plan);
    } else if (step.action == Action::kIssueWord) {
        const auto* const store{llvm::dyn_cast<llvm::StoreInst>(step.source)};
        const auto* const issued{store != nullptr ? store->getValueOperand() : step.source->getOperand(0)};
        const auto* const constant{llvm::dyn_cast<llvm::ConstantInt>(issued)};
        if (constant == nullptr) {
            plan.AddUnknownWord(scope.operation);
            scope.constants.Forget();
            return;
        }
        const auto word{static_cast<std::uint32_t>(constant->getZExtValue())};
        scope.constants.Issue(word, scope.operation, plan);
        const auto [address, value]{SplitConfigurationWord(word)};
        if (const auto mode{AddressModeAt(address)}; mode && WritesThreadConfiguration(word)) {
            plan.Add(scope.operation, *mode, AddressModeContent(value));
        }
    }
}

LoadPlan PlanLoads(const Program& program) {
    LoadPlan plan;
    std::vector<std::optional<OpenScope>> entered(program.blocks.size());
    entered.front() = OpenScope{};
    std::vector<unsigned> open{0};
    while (!open.empty()) {
        const auto index{open.back()};
        open.pop_back();
        auto scope{*entered[index]};
        scope.constants = {};
        for (const auto& step : program.blocks[index].steps) {
            AddLoads(step, program, scope, plan);
        }
        for (const auto& edge : program.blocks[index].edges) {
            if (!entered[edge.target]) {
                entered[edge.target] = scope;
                open.push_back(edge.target);
            }
        }
    }
    return plan;
}

class Translator {
    const llvm::Function& function_;
    const llvm::DataLayout& layout_;
    llvm::DenseMap<const llvm::Value*, unsigned> numbers_;
    llvm::DenseMap<const llvm::BasicBlock*, unsigned> block_numbers_;
    llvm::DenseMap<const llvm::GlobalVariable*, unsigned> tables_;
    llvm::DenseMap<const Instruction*, unsigned> events_;
    std::set<std::uint32_t> likely_values_{0, 1};
    std::unique_ptr<Program> program_{std::make_unique<Program>()};
    std::string failure_;

    void Fail(const llvm::Value& value) {
        if (failure_.empty()) {
            llvm::raw_string_ostream stream{failure_};
            stream << "unsupported: " << value;
        }
    }

    void CheckType(const llvm::Value& value) {
        const auto* const type{value.getType()};
        if (!type->isPointerTy() && (!type->isIntegerTy() || type->getIntegerBitWidth() > kMaxWidth)) {
            Fail(value);
        }
    }

    [[nodiscard]] unsigned WidthOf(const llvm::Value& value) {
        CheckType(value);
        return value.getType()->isIntegerTy() ? value.getType()->getIntegerBitWidth() : kMaxWidth;
    }

    unsigned AddValue(const llvm::Value* const key, const Value initial) {
        const auto [position, inserted]{
            numbers_.try_emplace(key, static_cast<unsigned>(program_->initial_values.size()))};
        if (inserted) {
            program_->initial_values.push_back(initial);
        }
        return position->second;
    }

    std::uint64_t AddressOf(const llvm::GlobalVariable& variable) {
        const auto [position, inserted]{tables_.try_emplace(&variable, static_cast<unsigned>(program_->tables.size()))};
        if (inserted) {
            std::string bytes;
            if (variable.isConstant() && variable.hasDefinitiveInitializer()) {
                const auto* const initializer{variable.getInitializer()};
                if (const auto* const elements{llvm::dyn_cast<llvm::ConstantDataSequential>(initializer)}) {
                    bytes = elements->getRawDataValues().str();
                } else if (initializer->isNullValue()) {
                    bytes.assign(layout_.getTypeAllocSize(initializer->getType()), '\0');
                } else {
                    Fail(variable);
                }
            }
            program_->tables.push_back(std::move(bytes));
        }
        return static_cast<std::uint64_t>(position->second + 1) << kAddressShift;
    }

    std::optional<std::uint64_t> ConstantAddress(const llvm::Constant& constant) {
        if (const auto* const variable{llvm::dyn_cast<llvm::GlobalVariable>(&constant)}) {
            return AddressOf(*variable);
        }
        const auto* const expression{llvm::dyn_cast<llvm::ConstantExpr>(&constant)};
        if (expression == nullptr) {
            return std::nullopt;
        }
        if (expression->getOpcode() == Instruction::IntToPtr) {
            const auto* const number{llvm::dyn_cast<llvm::ConstantInt>(expression->getOperand(0))};
            return number != nullptr ? std::optional{number->getZExtValue()} : std::nullopt;
        }
        if (const auto* const pointer{llvm::dyn_cast<llvm::GEPOperator>(expression)}) {
            APInt offset{layout_.getIndexTypeSizeInBits(pointer->getType()), 0};
            const auto base{ConstantAddress(*llvm::cast<llvm::Constant>(pointer->getPointerOperand()))};
            if (base && pointer->accumulateConstantOffset(layout_, offset)) {
                return *base + static_cast<std::uint64_t>(offset.getSExtValue());
            }
        }
        return std::nullopt;
    }

    unsigned Operand(const llvm::Value& value) {
        if (const auto found{numbers_.find(&value)}; found != numbers_.end()) {
            return found->second;
        }
        if (const auto* const number{llvm::dyn_cast<llvm::ConstantInt>(&value)}) {
            CheckType(value);
            return AddValue(&value, {number->getBitWidth() <= kMaxWidth ? number->getZExtValue() : 0, false});
        }
        if (llvm::isa<llvm::UndefValue>(value)) {
            return AddValue(&value, {0, true});
        }
        if (const auto* const constant{llvm::dyn_cast<llvm::Constant>(&value)}) {
            if (const auto address{ConstantAddress(*constant)}) {
                return AddValue(&value, {*address, false});
            }
            Fail(value);
            return 0;
        }
        CheckType(value);
        return AddValue(&value, {});
    }

    void NoteLikelyValue(const llvm::Value& value) {
        if (const auto* const number{llvm::dyn_cast<llvm::ConstantInt>(&value)}) {
            likely_values_.insert(
                static_cast<std::uint32_t>(
                    number->getValue().extractBitsAsZExtValue(std::min(number->getBitWidth(), 32U), 0)));
        }
    }

    Step NewStep(const Action action, const Instruction& source) {
        Step step;
        step.action = action;
        step.source = &source;
        step.operation = source.getOpcode();
        if (!source.getType()->isVoidTy()) {
            step.result = Operand(source);
            step.result_width = WidthOf(source);
        }
        return step;
    }

    void AddOperands(Step& step, const Instruction& source) {
        for (const auto& operand : source.operands()) {
            step.operands.push_back(Operand(*operand.get()));
        }
        step.width = WidthOf(*source.getOperand(0));
    }

    static bool IsInlinedInto(const llvm::DILocation* place, const llvm::DILocation& call) {
        while (place != nullptr && (place->getScope()->getSubprogram() != call.getScope()->getSubprogram() ||
                                    place->getInlinedAt() != call.getInlinedAt())) {
            place = place->getInlinedAt();
        }
        return place != nullptr;
    }

    llvm::SmallVector<unsigned, 1> ReportsAround(const Instruction& instruction) const {
        llvm::SmallVector<unsigned, 1> reports;
        for (const auto& [marker, number] : events_) {
            const auto kind{program_->events[number].kind};
            const llvm::DILocation* const place{marker->getDebugLoc()};
            constexpr std::array kReporters{EventKind::kInit, EventKind::kConfigure, EventKind::kReconfigure};
            if (llvm::is_contained(kReporters, kind) && place != nullptr && place->getInlinedAt() != nullptr &&
                IsInlinedInto(instruction.getDebugLoc(), *place->getInlinedAt())) {
                reports.push_back(number);
            }
        }
        return reports;
    }

    std::optional<Step> TranslateCall(const llvm::CallBase& call) {
        if (const auto event{events_.find(&call)}; event != events_.end()) {
            auto step{NewStep(Action::kEvent, call)};
            step.detail = event->second;
            for (const auto& argument : call.args()) {
                step.operands.push_back(Operand(*argument.get()));
                NoteLikelyValue(*argument.get());
            }
            return step;
        }
        if (const auto* const intrinsic{llvm::dyn_cast<llvm::IntrinsicInst>(&call)}) {
            if (intrinsic->isAssumeLikeIntrinsic() && intrinsic->getIntrinsicID() != llvm::Intrinsic::assume) {
                return std::nullopt;
            }
            const bool is_assumption{intrinsic->getIntrinsicID() == llvm::Intrinsic::assume};
            auto step{NewStep(is_assumption ? Action::kAssume : Action::kIntrinsic, call)};
            step.operation = intrinsic->getIntrinsicID();
            if (!is_assumption && !IsSupportedIntrinsic(intrinsic->getIntrinsicID())) {
                Fail(call);
                return std::nullopt;
            }
            for (const auto& argument : call.args()) {
                step.operands.push_back(Operand(*argument.get()));
            }
            step.width = WidthOf(*call.getArgOperand(0));
            return step;
        }
        if (const auto* const text{llvm::dyn_cast<llvm::InlineAsm>(call.getCalledOperand())}) {
            if (text->getAsmString().empty()) {
                return std::nullopt;
            }
            if (!text->getAsmString().starts_with(".ttinsn") || call.arg_size() != 1) {
                Fail(call);
                return std::nullopt;
            }
            auto step{NewStep(Action::kIssueWord, call)};
            step.operands.push_back(Operand(*call.getArgOperand(0)));
            step.reports = ReportsAround(call);
            return step;
        }
        const auto* const callee{call.getCalledFunction()};
        if (callee != nullptr && callee->getName().starts_with("__builtin_rvtt_sfp")) {
            if (!call.hasStructRetAttr()) {
                Fail(call);
                return std::nullopt;
            }
            auto step{NewStep(Action::kCompiledCode, call)};
            if (callee->getName() == "__builtin_rvtt_sfpload") {
                const auto& mode{*call.getArgOperand(call.arg_size() - 1)};
                if (!mode.getType()->isIntegerTy(32)) {
                    Fail(call);
                    return std::nullopt;
                }
                step.operands.push_back(Operand(mode));
            }
            return step;
        }
        const bool is_harmless{call.onlyReadsMemory() || call.onlyAccessesArgMemory()};
        return NewStep(is_harmless ? Action::kChoose : Action::kUnknownCall, call);
    }

    std::optional<Step> TranslateLoad(const llvm::LoadInst& load) {
        const auto* const place{load.getPointerOperand()->stripInBoundsOffsets()};
        const auto* const variable{llvm::dyn_cast<llvm::GlobalVariable>(place)};
        if (load.isVolatile() || variable == nullptr || !variable->isConstant()) {
            return NewStep(Action::kChoose, load);
        }
        auto step{NewStep(Action::kLoad, load)};
        step.operands.push_back(Operand(*load.getPointerOperand()));
        return step;
    }

    std::optional<Step> TranslateStore(const llvm::StoreInst& store) {
        const auto* const constant{llvm::dyn_cast<llvm::Constant>(store.getPointerOperand())};
        const auto address{constant != nullptr ? ConstantAddress(*constant) : std::nullopt};
        const bool is_template{
            address && *address >= kMacroOperationTemplate &&
            *address < kMacroOperationTemplate + kTemplateWordCount * kWordBytes};
        if (!store.isVolatile() || (address != kInstructionBuffer && !is_template) ||
            !store.getValueOperand()->getType()->isIntegerTy(32)) {
            Fail(store);
            return std::nullopt;
        }
        auto step{NewStep(is_template ? Action::kStoreTemplate : Action::kIssueWord, store)};
        step.reports = ReportsAround(store);
        step.operands.push_back(Operand(*store.getValueOperand()));
        step.detail = is_template ? static_cast<unsigned>((*address - kMacroOperationTemplate) / kWordBytes) : 0;
        return step;
    }

    std::optional<Step> TranslateOffset(const llvm::GetElementPtrInst& pointer) {
        auto step{NewStep(Action::kOffset, pointer)};
        const unsigned width{layout_.getIndexTypeSizeInBits(pointer.getType())};
        llvm::SmallMapVector<llvm::Value*, APInt, 4> variables;
        APInt constant{width, 0};
        if (!pointer.collectOffset(layout_, width, variables, constant)) {
            Fail(pointer);
            return std::nullopt;
        }
        step.offset = static_cast<std::uint64_t>(constant.getSExtValue());
        step.operands.push_back(Operand(*pointer.getPointerOperand()));
        for (const auto& [index, scale] : variables) {
            step.operands.push_back(Operand(*index));
            step.scales.push_back(scale.getSExtValue());
            step.widths.push_back(WidthOf(*index));
        }
        return step;
    }

    std::optional<Step> Translate(const Instruction& instruction) {
        program_->may_become_undefined |= CanProducePoison(instruction);
        if (const auto* const call{llvm::dyn_cast<llvm::CallInst>(&instruction)}) {
            return TranslateCall(*call);
        }
        if (const auto* const load{llvm::dyn_cast<llvm::LoadInst>(&instruction)}) {
            return TranslateLoad(*load);
        }
        if (const auto* const store{llvm::dyn_cast<llvm::StoreInst>(&instruction)}) {
            return TranslateStore(*store);
        }
        if (const auto* const pointer{llvm::dyn_cast<llvm::GetElementPtrInst>(&instruction)}) {
            return TranslateOffset(*pointer);
        }
        std::optional<Action> action;
        if (llvm::isa<llvm::BinaryOperator>(instruction)) {
            action = Action::kBinary;
        } else if (llvm::isa<llvm::ICmpInst>(instruction)) {
            action = Action::kCompare;
        } else if (llvm::isa<llvm::SelectInst>(instruction)) {
            action = Action::kSelect;
        } else if (llvm::isa<llvm::ZExtInst, llvm::SExtInst, llvm::TruncInst>(instruction)) {
            action = Action::kCast;
        } else if (llvm::isa<llvm::FreezeInst>(instruction)) {
            action = Action::kFreeze;
        } else {
            Fail(instruction);
            return std::nullopt;
        }
        auto step{NewStep(*action, instruction)};
        AddOperands(step, instruction);
        if (const auto* const compare{llvm::dyn_cast<llvm::ICmpInst>(&instruction)}) {
            step.operation = compare->getPredicate();
            if (!compare->getOperand(0)->getType()->isIntegerTy()) {
                Fail(instruction);
            }
        }
        for (const auto& operand : instruction.operands()) {
            NoteLikelyValue(*operand.get());
        }
        return step;
    }

    unsigned AddEdge(Block& block, const llvm::BasicBlock& from, const llvm::BasicBlock& to) {
        Edge edge{block_numbers_.lookup(&to), &from, &to, {}};
        for (const auto& phi : to.phis()) {
            edge.copies.emplace_back(Operand(phi), Operand(*phi.getIncomingValueForBlock(&from)));
        }
        block.edges.push_back(std::move(edge));
        return static_cast<unsigned>(block.edges.size() - 1);
    }

    void TranslateTerminator(const llvm::BasicBlock& source, Block& block) {
        block.terminator = source.getTerminator();
        if (const auto* const branch{llvm::dyn_cast<llvm::BranchInst>(block.terminator)}) {
            AddEdge(block, source, *branch->getSuccessor(0));
            if (branch->isConditional()) {
                block.selector = Operand(*branch->getCondition());
                block.cases[0] = AddEdge(block, source, *branch->getSuccessor(1));
            }
        } else if (const auto* const choice{llvm::dyn_cast<llvm::SwitchInst>(block.terminator)}) {
            CheckType(*choice->getCondition());
            block.selector = Operand(*choice->getCondition());
            AddEdge(block, source, *choice->getDefaultDest());
            for (const auto& option : choice->cases()) {
                NoteLikelyValue(*option.getCaseValue());
                block.cases[option.getCaseValue()->getValue().extractBitsAsZExtValue(
                    std::min(option.getCaseValue()->getBitWidth(), kMaxWidth), 0)] =
                    AddEdge(block, source, *option.getCaseSuccessor());
            }
        } else if (!llvm::isa<llvm::ReturnInst, llvm::UnreachableInst>(block.terminator)) {
            Fail(*block.terminator);
        }
    }

    void DecodeMarkers() {
        for (const auto& block : function_) {
            for (const auto& instruction : block) {
                const auto* const call{llvm::dyn_cast<llvm::CallInst>(&instruction)};
                if (auto event{call != nullptr ? DecodeMarker(*call, program_->vocabulary) : std::nullopt}) {
                    events_[call] = static_cast<unsigned>(program_->events.size());
                    program_->events.push_back(std::move(*event));
                }
            }
        }
    }

public:
    explicit Translator(const llvm::Function& function) :
        function_(function), layout_(function.getParent()->getDataLayout()) {}

    llvm::Expected<std::unique_ptr<const Program>> Run() {
        program_->function = &function_;
        DecodeMarkers();
        for (const auto& argument : function_.args()) {
            Operand(argument);
            program_->argument_widths.push_back(WidthOf(argument));
        }
        for (const auto& block : function_) {
            block_numbers_.try_emplace(&block, static_cast<unsigned>(block_numbers_.size()));
        }
        for (const auto& block : function_) {
            Block translated;
            for (const auto& instruction : block) {
                if (llvm::isa<llvm::PHINode>(instruction) || instruction.isTerminator()) {
                    continue;
                }
                if (auto step{Translate(instruction)}) {
                    translated.steps.push_back(std::move(*step));
                }
            }
            TranslateTerminator(block, translated);
            program_->blocks.push_back(std::move(translated));
        }
        if (!failure_.empty()) {
            return llvm::createStringError(failure_);
        }
        program_->likely_values.assign(likely_values_.begin(), likely_values_.end());
        program_->loads = PlanLoads(*program_);
        return std::move(program_);
    }
};

class Run {
    const Program& program_;
    RunMemory& memory_;
    Choices& choices_;
    RunObserver& observer_;

    [[nodiscard]] APInt Number(const Step& step, const std::size_t operand, const unsigned width) const {
        return {width, memory_.values[step.operands[operand]].bits};
    }

    [[nodiscard]] bool AnyPoison(const Step& step) const {
        return llvm::any_of(step.operands, [&](const unsigned operand) { return memory_.values[operand].is_poison; });
    }

    [[nodiscard]] Value Chosen(const unsigned width) const {
        const auto bits{choices_.Value(width)};
        return {width < kMaxWidth ? bits & ((std::uint64_t{1} << width) - 1) : bits, false};
    }

    std::optional<Value> Binary(const Step& step) const {
        if (IsDivision(step.operation)) {
            if (memory_.values[step.operands[1]].is_poison) {
                return std::nullopt;
            }
            const auto left{Number(step, 0, step.width)};
            const auto right{Number(step, 1, step.width)};
            const auto quotient{Divide(step.operation, left, right)};
            if (!quotient) {
                return std::nullopt;
            }
            const bool is_inexact{
                llvm::isa<llvm::PossiblyExactOperator>(step.source) && FlagsOf(*step.source).is_exact &&
                *quotient * right != left};
            return Value{quotient->getZExtValue(), AnyPoison(step) || is_inexact};
        }
        if (AnyPoison(step)) {
            return Value{0, true};
        }
        return Combine(step.operation, Number(step, 0, step.width), Number(step, 1, step.width), FlagsOf(*step.source));
    }

    [[nodiscard]] Value Cast(const Step& step) const {
        const auto source{Number(step, 0, step.width)};
        switch (step.operation) {
            case Instruction::ZExt: return {source.getZExtValue(), step.source->hasNonNeg() && source.isNegative()};
            case Instruction::SExt: return {source.sext(step.result_width).getZExtValue(), false};
            default: break;
        }
        const auto& truncation{llvm::cast<llvm::TruncInst>(*step.source)};
        const auto result{source.trunc(step.result_width)};
        return {
            result.getZExtValue(),
            (truncation.hasNoUnsignedWrap() && result.zext(step.width) != source) ||
                (truncation.hasNoSignedWrap() && result.sext(step.width) != source)};
    }

    [[nodiscard]] Value Compare(const Step& step) const {
        const auto left{Number(step, 0, step.width)};
        const auto right{Number(step, 1, step.width)};
        const auto& compare{llvm::cast<llvm::ICmpInst>(*step.source)};
        return {
            llvm::ICmpInst::compare(left, right, static_cast<llvm::CmpInst::Predicate>(step.operation)) ? 1U : 0U,
            compare.hasSameSign() && left.isNegative() != right.isNegative()};
    }

    [[nodiscard]] Value Offset(const Step& step) const {
        std::uint64_t address{memory_.values[step.operands[0]].bits + step.offset};
        for (std::size_t index{0}; index < step.scales.size(); ++index) {
            const auto number{Number(step, index + 1, step.widths[index])};
            address += static_cast<std::uint64_t>(number.getSExtValue() * step.scales[index]);
        }
        return {address, false};
    }

    [[nodiscard]] std::optional<Value> Load(const Step& step) const {
        constexpr unsigned kByte{8};
        const auto address{memory_.values[step.operands[0]].bits};
        const auto table{(address >> kAddressShift) - 1};
        const auto offset{address & ((std::uint64_t{1} << kAddressShift) - 1)};
        const unsigned size{(step.result_width + kByte - 1) / kByte};
        if (table >= program_.tables.size() || offset + size > program_.tables[table].size()) {
            return std::nullopt;
        }
        std::uint64_t bits{0};
        for (unsigned byte{0}; byte < size; ++byte) {
            bits |= static_cast<std::uint64_t>(static_cast<unsigned char>(program_.tables[table][offset + byte]))
                    << (kByte * byte);
        }
        return Value{bits, false};
    }

    [[nodiscard]] Value Intrinsic(const Step& step) const {
        llvm::SmallVector<APInt, 3> operands;
        for (std::size_t index{0}; index < step.operands.size(); ++index) {
            const unsigned width{llvm::cast<llvm::CallBase>(step.source)
                                     ->getArgOperand(static_cast<unsigned>(index))
                                     ->getType()
                                     ->getIntegerBitWidth()};
            operands.push_back(Number(step, index, width));
        }
        const auto result{EvaluateIntrinsic(step.operation, operands)};
        return result ? Value{result->getZExtValue(), false} : Value{0, true};
    }

    std::optional<Value> Evaluate(const Step& step) const {
        switch (step.action) {
            case Action::kBinary: return Binary(step);
            case Action::kSelect: {
                const auto& condition{memory_.values[step.operands[0]]};
                return condition.is_poison ? Value{0, true}
                                           : memory_.values[step.operands[condition.bits != 0 ? 1 : 2]];
            }
            case Action::kFreeze: return AnyPoison(step) ? Chosen(step.result_width) : memory_.values[step.operands[0]];
            case Action::kChoose: return Chosen(step.result_width);
            case Action::kLoad: return AnyPoison(step) ? std::nullopt : Load(step);
            default: break;
        }
        if (AnyPoison(step)) {
            return Value{0, true};
        }
        switch (step.action) {
            case Action::kCompare: return Compare(step);
            case Action::kCast: return Cast(step);
            case Action::kOffset: return Offset(step);
            default: return Intrinsic(step);
        }
    }

    [[nodiscard]] RegisterMachine::Operation CurrentOperation() const {
        return memory_.scope ? std::optional{memory_.scope->operation} : std::nullopt;
    }

    bool WriteThreadConfiguration(const Step& step, const std::uint32_t word) {
        constexpr std::uint32_t kAddresses{57};
        const auto [address, value]{SplitConfigurationWord(word)};
        if (address == 0 || address >= kAddresses) {
            return false;
        }
        memory_.registers.WriteThreadConfiguration(address, value);
        for (const auto event : step.reports) {
            memory_.state.Program(address, program_.events[event]);
        }
        if (step.reports.empty()) {
            memory_.state.Overwrite(address, choices_);
        }
        return true;
    }

    bool AccessRegisters(const Step& step) {
        const auto& word{memory_.values[step.operands[0]]};
        if (word.is_poison) {
            return false;
        }
        const auto bits{static_cast<std::uint32_t>(word.bits)};
        memory_.found.Clear();
        if (step.action == Action::kIssueWord && WritesThreadConfiguration(bits)) {
            ReportRegisters(step, memory_.state.IsSilent());
            return !memory_.registers.IsRecording() && WriteThreadConfiguration(step, bits);
        }
        if (step.reports.empty() && (step.action == Action::kStoreTemplate || ProgramsMacroOperation(bits))) {
            memory_.state.ProgramUnseated(choices_);
        }
        if (step.action == Action::kStoreTemplate) {
            return memory_.registers.StoreTemplate(step.detail, bits, CurrentOperation());
        }
        const bool is_defined{memory_.registers.Issue(bits, CurrentOperation(), memory_.found)};
        ReportRegisters(step, memory_.state.IsSilent());
        return is_defined;
    }

    void ReportRegisters(const Step& step, const bool is_silent) {
        observer_.UseRegisters(*step.source, is_silent, memory_.found);
    }

    bool RunCompiledCode(const Step& step) {
        memory_.found.Clear();
        if (!step.operands.empty()) {
            const auto& mode{memory_.values[step.operands[0]]};
            constexpr std::uint64_t kModes{4};
            if (mode.is_poison || mode.bits >= kModes) {
                return false;
            }
            memory_.registers.LoadFromDst(static_cast<unsigned>(mode.bits), CurrentOperation(), memory_.found);
        }
        memory_.registers.RunCompiledCode(CurrentOperation(), choices_);
        ReportRegisters(step, memory_.state.IsSilent());
        return !memory_.registers.IsRecording();
    }

    bool CallUnknown(const Step& step) {
        if (memory_.registers.IsRecording()) {
            return false;
        }
        const bool is_silent{memory_.state.IsSilent()};
        memory_.state.Havoc(choices_);
        memory_.found.Clear();
        memory_.registers.Havoc(
            CurrentOperation(), static_cast<std::uint32_t>(program_.vocabulary.owner_count()), choices_, memory_.found);
        ReportRegisters(step, is_silent);
        if (step.result) {
            memory_.values[*step.result] = Chosen(step.result_width);
        }
        return true;
    }

    bool EnterScope(const Event& event) {
        if (memory_.scope) {
            ++memory_.scope->nested;
            return true;
        }
        memory_.scope = {event.owner, 0};
        observer_.EnterRegion();
        return true;
    }

    bool LeaveScope() {
        if (!memory_.scope) {
            return false;
        }
        if (memory_.scope->nested != 0) {
            --memory_.scope->nested;
            return true;
        }
        memory_.scope.reset();
        observer_.EnterRegion();
        return true;
    }

    bool ExecuteMarker(const Step& step) {
        const auto& event{program_.events[step.detail]};
        const bool is_silent{memory_.state.IsSilent()};
        if (AnyPoison(step) || memory_.registers.IsRecording() || (event.kind == EventKind::kSilentPop && !is_silent)) {
            return false;
        }
        switch (event.kind) {
            case EventKind::kRemark: return true;
            case EventKind::kUndescribed: memory_.state.HavocUnset(choices_); return true;
            case EventKind::kEnterOperation: return EnterScope(event);
            case EventKind::kLeaveOperation: return LeaveScope();
            case EventKind::kThreadInit:
                memory_.registers.Reset();
                observer_.EnterRegion();
                break;
            default: break;
        }
        memory_.arguments.clear();
        for (const auto operand : step.operands) {
            memory_.arguments.push_back(static_cast<std::uint32_t>(memory_.values[operand].bits));
        }
        memory_.violated.clear();
        memory_.state.Apply(event, memory_.arguments, memory_.violated);
        observer_.Visit(*step.source, is_silent, memory_.violated);
        return true;
    }

    bool ExecuteStep(const Step& step) {
        switch (step.action) {
            case Action::kAssume: {
                const auto& condition{memory_.values[step.operands[0]]};
                return !condition.is_poison && condition.bits != 0;
            }
            case Action::kEvent: return ExecuteMarker(step);
            case Action::kIssueWord:
            case Action::kStoreTemplate: return AccessRegisters(step);
            case Action::kUnknownCall: return CallUnknown(step);
            case Action::kCompiledCode: return RunCompiledCode(step);
            default: break;
        }
        const auto value{Evaluate(step)};
        if (value) {
            memory_.values[*step.result] = *value;
        }
        return value.has_value();
    }

    const Block& Take(const Edge& edge) {
        memory_.copied.clear();
        for (const auto& [target, source] : edge.copies) {
            memory_.copied.push_back(memory_.values[source]);
        }
        for (const auto& [copy, value] : llvm::zip_equal(edge.copies, memory_.copied)) {
            memory_.values[copy.first] = value;
        }
        observer_.Enter(*edge.from, *edge.to);
        return program_.blocks[edge.target];
    }

    void Finish(const Instruction& site) {
        memory_.violated.clear();
        Event leave;
        leave.kind = EventKind::kExit;
        memory_.state.Apply(leave, {}, memory_.violated);
        observer_.Visit(site, memory_.state.IsSilent(), memory_.violated);
    }

    [[nodiscard]] RunStatus Stop() const {
        constexpr std::uint32_t kMaxDepth{16};
        if (memory_.state.SilentDepth() > kMaxDepth) {
            return RunStatus::kUndefined;
        }
        return RunStatus::kStepLimit;
    }

public:
    Run(const Program& program, RunMemory& memory, Choices& choices, RunObserver& observer) :
        program_(program), memory_(memory), choices_(choices), observer_(observer) {
        memory_.state.Reset();
        memory_.registers.Reset();
        memory_.scope.reset();
        memory_.values = program_.initial_values;
        for (std::size_t index{0}; index < program_.argument_widths.size(); ++index) {
            memory_.values[index] = Chosen(program_.argument_widths[index]);
        }
    }

    RunStatus Execute(const std::size_t step_limit) {
        const Block* block{&program_.blocks.front()};
        std::size_t executed{0};
        while (true) {
            for (const auto& step : block->steps) {
                if (++executed > step_limit) {
                    return Stop();
                }
                if (!ExecuteStep(step)) {
                    return RunStatus::kUndefined;
                }
            }
            if (block->edges.empty()) {
                if (llvm::isa<llvm::UnreachableInst>(block->terminator) || memory_.state.IsSilent() || memory_.scope ||
                    memory_.registers.IsRecording()) {
                    return RunStatus::kUndefined;
                }
                Finish(*block->terminator);
                return RunStatus::kReturned;
            }
            if (++executed > step_limit) {
                return Stop();
            }
            unsigned edge{0};
            if (block->selector) {
                const auto& selector{memory_.values[*block->selector]};
                if (selector.is_poison) {
                    return RunStatus::kUndefined;
                }
                const auto found{block->cases.find(selector.bits)};
                edge = found != block->cases.end() ? found->second : 0;
            }
            block = &Take(block->edges[edge]);
        }
    }
};

}  // namespace

Interpreter::Interpreter(std::unique_ptr<const Program> program, const bool tracks_data_registers) :
    program_(std::move(program)), memory_(std::make_unique<RunMemory>(*program_, tracks_data_registers)) {}
Interpreter::Interpreter(Interpreter&&) noexcept = default;
Interpreter& Interpreter::operator=(Interpreter&&) noexcept = default;
Interpreter::~Interpreter() = default;

llvm::Expected<Interpreter> Interpreter::Create(const llvm::Function& function, const bool tracks_data_registers) {
    auto program{Translator{function}.Run()};
    if (!program) {
        return program.takeError();
    }
    return Interpreter{std::move(*program), tracks_data_registers};
}

RunStatus Interpreter::Run(Choices& choices, RunObserver& observer, const std::size_t step_limit) {
    return reference::Run{*program_, *memory_, choices, observer}.Execute(step_limit);
}

bool Interpreter::MayBecomeUndefined() const { return program_->may_become_undefined; }

std::string Interpreter::Name(const Obligation& obligation) const {
    switch (obligation.rule) {
        case Rule::kSeat:
        case Rule::kLive:
        case Rule::kDuty:
        case Rule::kStartup: return NameUnitObligation(obligation.rule, obligation.group);
        case Rule::kField:
        case Rule::kSnapshot:
            return NameFieldObligation(obligation.rule, program_->vocabulary.FieldName(obligation.subject));
        case Rule::kWindow:
        case Rule::kBalance: return NameWindowObligation(obligation.rule, obligation.group, obligation.subject);
        case Rule::kAssertion: return NameAssertion();
        case Rule::kOwner: return NameRegisterObligation(obligation.subject);
        case Rule::kAddressMode: return NameAddressModeObligation(obligation.subject);
    }
    return {};
}

}  // namespace tt::lint::reference
