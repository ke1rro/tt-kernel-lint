#include "soundness_generator.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <optional>
#include <random>
#include <utility>
#include <vector>

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/raw_ostream.h"

#include "soundness_markers.hpp"

namespace tt::lint::soundness {
namespace {

using llvm::BasicBlock;
using llvm::Value;

constexpr unsigned kNumberWidth{32};
constexpr unsigned kReplaySlots{32};
constexpr unsigned kReplayCell{8};
constexpr unsigned kTemplateWords{9};
constexpr std::uint32_t kInstructionBuffer{0xffe40000};
constexpr std::uint32_t kMacroOperationTemplate{0xffb80000};
constexpr std::uint32_t kNothing{0x02000000};
constexpr std::uint32_t kSetMacroMask{0x03000000};

class Random {
    std::mt19937_64 engine_;

public:
    explicit Random(const std::uint64_t seed) : engine_(seed) {}
    std::uint64_t Bits() { return engine_(); }
    unsigned Below(const std::size_t limit) { return static_cast<unsigned>(engine_() % limit); }
    bool Chance(const unsigned percent) { return Below(100) < percent; }
    template <class Range>
    const auto& From(const Range& range) {
        return *std::next(std::begin(range), Below(std::size(range)));
    }
};

/** Program features that one seed uses. */
struct Features {
    bool windows{true};
    bool operations{false};
    bool registers{false};
    bool assertions{false};
    bool silence{false};
    bool split_silence{false};
    bool remarks{false};
    bool unreported_writes{false};
    bool unknown_calls{false};
    bool tables{false};
    bool narrow{false};
    bool wide{false};
    bool switches{false};
    bool selects{false};
    bool loops{true};
    bool extreme_numbers{false};
    bool symbolic_windows{false};
    bool wrap_flags{false};
};

Features ChooseFeatures(Random& random) {
    Features features;
    for (auto* const feature :
         {&features.operations,
          &features.assertions,
          &features.silence,
          &features.split_silence,
          &features.remarks,
          &features.unknown_calls,
          &features.tables,
          &features.narrow,
          &features.wide,
          &features.switches,
          &features.selects,
          &features.extreme_numbers,
          &features.symbolic_windows}) {
        *feature = random.Chance(35);
    }
    features.loops = random.Chance(80);
    features.registers = random.Chance(30);
    features.wrap_flags = random.Chance(15);
    features.windows = random.Chance(80) || !(features.operations || features.registers || features.assertions);
    features.split_silence &= random.Chance(50);
    features.unreported_writes = features.operations && random.Chance(40);
    return features;
}

struct OpenLoop {
    BasicBlock* header{nullptr};
    BasicBlock* exit{nullptr};
    std::vector<llvm::PHINode*> phis;
    std::vector<std::pair<BasicBlock*, Value*>> leaving;
    unsigned step{1};
    std::size_t scopes{0};
};

/** Owner of an operation scope that is open at the insertion point, or nothing for a silent zone. */
using OpenScope = std::optional<unsigned>;

class Generator {
    Random random_;
    Features features_;
    bool with_data_registers_;
    bool has_masked_loop_{false};
    llvm::Module& module_;
    llvm::Function& function_;
    MarkerFactory markers_;
    llvm::IRBuilder<> builder_;

    std::vector<unsigned> units_;
    std::vector<std::uint64_t> constants_;
    std::vector<Value*> values_;
    std::vector<OpenLoop> loops_;
    std::vector<OpenScope> scopes_;
    unsigned locked_scopes_{0};
    int budget_{0};
    llvm::GlobalVariable* device_{nullptr};
    llvm::GlobalVariable* table_{nullptr};
    unsigned table_width_{kNumberWidth};
    unsigned table_size_{0};

    llvm::IntegerType* Integer(const unsigned width) { return builder_.getIntNTy(width); }

    llvm::ConstantInt* Constant(const unsigned width, const std::uint64_t bits) {
        return llvm::ConstantInt::get(builder_.getContext(), llvm::APInt(width, bits, false, true));
    }

    Value* Remember(Value* const value) {
        if (!llvm::isa<llvm::Constant>(value)) {
            values_.push_back(value);
        }
        return value;
    }

    std::uint64_t AnyConstant() {
        const auto base{random_.From(constants_)};
        constexpr unsigned kStyles{8};
        switch (random_.Below(kStyles)) {
            case 0: return base + 1;
            case 1: return base - 1;
            case 2: return random_.Below(4);
            default: return base;
        }
    }

    unsigned AnyWidth() {
        if (features_.narrow && random_.Chance(35)) {
            return random_.Chance(70) ? 8 : 16;
        }
        return features_.wide && random_.Chance(40) ? 64 : kNumberWidth;
    }

    Value* Existing(const unsigned width) {
        std::vector<Value*> fitting;
        for (auto* const value : values_) {
            if (value->getType()->isIntegerTy(width)) {
                fitting.push_back(value);
            }
        }
        if (fitting.empty()) {
            return nullptr;
        }
        const std::size_t recent{std::min<std::size_t>(fitting.size(), 4)};
        return random_.Chance(60) ? fitting[fitting.size() - 1 - random_.Below(recent)] : random_.From(fitting);
    }

    Value* Resize(Value* const value, const unsigned width) {
        const unsigned present{value->getType()->getIntegerBitWidth()};
        if (present == width) {
            return value;
        }
        if (present > width) {
            return Remember(builder_.CreateTrunc(value, Integer(width)));
        }
        const bool is_signed{present != 1 && random_.Chance(35)};
        return Remember(
            is_signed ? builder_.CreateSExt(value, Integer(width)) : builder_.CreateZExt(value, Integer(width)));
    }

    Value* DeviceValue(const unsigned width) {
        if (random_.Chance(70)) {
            auto* const load{builder_.CreateLoad(Integer(width), device_, true)};
            return Remember(load);
        }
        const auto name{"read_device" + std::to_string(width)};
        auto* const reader{llvm::cast<llvm::Function>(
            module_.getOrInsertFunction(name, llvm::FunctionType::get(Integer(width), false)).getCallee())};
        reader->setOnlyReadsMemory();
        reader->setDoesNotThrow();
        return Remember(builder_.CreateCall(reader));
    }

    Value* UnknownCall(const unsigned width) {
        const auto name{"next_value" + std::to_string(width)};
        auto* const callee{llvm::cast<llvm::Function>(
            module_.getOrInsertFunction(name, llvm::FunctionType::get(Integer(width), false)).getCallee())};
        callee->setDoesNotThrow();
        return Remember(builder_.CreateCall(callee));
    }

    Value* EntryNumber(const unsigned width) { return Constant(width, random_.Below(table_size_)); }

    Value* NumberOrEntryNumber(const unsigned width) {
        return features_.tables && random_.Chance(50) ? EntryNumber(width) : Number(width, 1);
    }

    Value* ChosenEntryNumber() {
        const unsigned width{random_.Chance(30) ? 8U : kNumberWidth};
        auto* chosen{EntryNumber(width)};
        for (unsigned choices{1 + random_.Below(2)}; choices > 0; --choices) {
            chosen = random_.Chance(50) ? builder_.CreateSelect(Condition(0), chosen, EntryNumber(width))
                                        : builder_.CreateSelect(Condition(0), EntryNumber(width), chosen);
        }
        return Remember(builder_.CreateZExt(chosen, Integer(kNumberWidth)));
    }

    Value* MergedNumber() {
        std::vector<Value*> merged;
        for (auto* const value : values_) {
            if (llvm::isa<llvm::PHINode>(value) && value->getType()->isIntegerTy(kNumberWidth)) {
                merged.push_back(value);
            }
        }
        return merged.empty() ? ChosenEntryNumber() : random_.From(merged);
    }

    Value* EntryIndex() {
        const auto style{random_.Below(100)};
        if (style < 25) {
            return ChosenEntryNumber();
        }
        if (style < 50) {
            return MergedNumber();
        }
        auto* const index{Number(kNumberWidth, 1)};
        return random_.Chance(70) ? Remember(builder_.CreateAnd(index, Constant(kNumberWidth, table_size_ - 1)))
                                  : index;
    }

    Value* TableEntry() {
        auto* const index{EntryIndex()};
        auto* const place{
            builder_.CreateInBoundsGEP(table_->getValueType(), table_, {Constant(kNumberWidth, 0), index})};
        return Remember(builder_.CreateLoad(Integer(table_width_), place));
    }

    Value* Operation(const unsigned width, const unsigned depth) {
        constexpr std::array kOperators{
            llvm::Instruction::Add,
            llvm::Instruction::Add,
            llvm::Instruction::Sub,
            llvm::Instruction::Mul,
            llvm::Instruction::And,
            llvm::Instruction::And,
            llvm::Instruction::Or,
            llvm::Instruction::Xor,
            llvm::Instruction::Shl,
            llvm::Instruction::LShr,
            llvm::Instruction::AShr,
            llvm::Instruction::UDiv,
            llvm::Instruction::URem};
        const auto operation{random_.From(kOperators)};
        auto* const left{Number(width, depth)};
        const bool is_shift{llvm::Instruction::isShift(operation)};
        const bool is_division{operation == llvm::Instruction::UDiv || operation == llvm::Instruction::URem};
        Value* right{nullptr};
        if (is_shift) {
            right = Constant(width, random_.Below(std::min(width, random_.Chance(80) ? 4U : width)));
        } else if (is_division) {
            right = Constant(width, 1 + random_.Below(5));
        } else if (operation == llvm::Instruction::Mul) {
            right = Constant(width, 2 + random_.Below(5));
        } else if (operation == llvm::Instruction::And && random_.Chance(70)) {
            right = Constant(width, 1 + random_.Below(7));
        } else {
            right = random_.Chance(60) ? Constant(width, AnyConstant()) : Number(width, depth);
        }
        auto* const result{builder_.CreateBinOp(operation, left, right)};
        if (auto* const instruction{llvm::dyn_cast<llvm::OverflowingBinaryOperator>(result)};
            instruction != nullptr && llvm::isa<llvm::Instruction>(result) && features_.wrap_flags &&
            random_.Chance(50)) {
            auto* const wrapping{llvm::cast<llvm::Instruction>(result)};
            wrapping->setHasNoUnsignedWrap(random_.Chance(50));
            wrapping->setHasNoSignedWrap(random_.Chance(50));
        }
        return Remember(result);
    }

    Value* Number(const unsigned width, const unsigned depth) {
        const auto style{random_.Below(100)};
        if (depth == 0 || style < 35) {
            auto* const known{Existing(width)};
            return known != nullptr && !random_.Chance(20) ? known : Constant(width, AnyConstant());
        }
        if (style < 50) {
            return Constant(width, AnyConstant());
        }
        if (style < 68) {
            return Operation(width, depth - 1);
        }
        if (style < 78) {
            const unsigned source{AnyWidth()};
            return source == width && !values_.empty() ? Resize(random_.From(values_), width)
                                                       : Resize(Number(source, depth - 1), width);
        }
        if (style < 85 && features_.selects) {
            auto* const condition{Condition(depth - 1)};
            auto* const chosen{Number(width, depth - 1)};
            return Remember(builder_.CreateSelect(condition, chosen, Number(width, depth - 1)));
        }
        if (style < 90 && features_.tables) {
            return Resize(TableEntry(), width);
        }
        if (style < 92) {
            constexpr std::array kChoices{
                llvm::Intrinsic::umin, llvm::Intrinsic::umax, llvm::Intrinsic::smin, llvm::Intrinsic::smax};
            const auto chosen{random_.From(kChoices)};
            auto* const left{Number(width, depth - 1)};
            return Remember(builder_.CreateBinaryIntrinsic(chosen, left, Number(width, depth - 1)));
        }
        if (style < 93) {
            return Remember(builder_.CreateFreeze(Number(width, depth - 1)));
        }
        return DeviceValue(width);
    }

    Value* Comparison(const unsigned depth) {
        constexpr std::array kPredicates{
            llvm::CmpInst::ICMP_EQ,
            llvm::CmpInst::ICMP_EQ,
            llvm::CmpInst::ICMP_NE,
            llvm::CmpInst::ICMP_ULT,
            llvm::CmpInst::ICMP_ULT,
            llvm::CmpInst::ICMP_ULE,
            llvm::CmpInst::ICMP_UGT,
            llvm::CmpInst::ICMP_UGE,
            llvm::CmpInst::ICMP_SLT,
            llvm::CmpInst::ICMP_SLE,
            llvm::CmpInst::ICMP_SGT,
            llvm::CmpInst::ICMP_SGE};
        const unsigned width{AnyWidth()};
        auto* const left{Number(width, depth)};
        auto* const right{random_.Chance(70) ? Constant(width, AnyConstant()) : Number(width, depth)};
        return Remember(builder_.CreateICmp(random_.From(kPredicates), left, right));
    }

    Value* Condition(const unsigned depth) {
        const auto style{random_.Below(100)};
        if (style < 20) {
            if (auto* const known{Existing(1)}) {
                return known;
            }
        }
        if (style < 30) {
            return Remember(builder_.CreateTrunc(DeviceValue(random_.Chance(50) ? kNumberWidth : 8), Integer(1)));
        }
        if (style < 45 && depth != 0) {
            auto* const left{Condition(depth - 1)};
            auto* const right{Condition(depth - 1)};
            switch (random_.Below(5)) {
                case 0: return Remember(builder_.CreateAnd(left, right));
                case 1: return Remember(builder_.CreateOr(left, right));
                case 2: return Remember(builder_.CreateLogicalAnd(left, right));
                case 3: return Remember(builder_.CreateLogicalOr(left, right));
                default: return Remember(builder_.CreateNot(left));
            }
        }
        return Comparison(std::min(depth, 1U));
    }

    void Mark(llvm::Function* const marker, const llvm::ArrayRef<Value*> arguments = {}) {
        builder_.CreateCall(marker, arguments);
    }

    Value* Amount() {
        if (random_.Chance(45)) {
            return Constant(kNumberWidth, AnyConstant());
        }
        if (features_.narrow && random_.Chance(30)) {
            return Remember(builder_.CreateZExt(Number(random_.Chance(70) ? 8 : 16, 1), Integer(kNumberWidth)));
        }
        return Number(kNumberWidth, 2);
    }

    static bool IsSection(const unsigned window) { return window == 0 || window == 3; }

    Value* Instance(const unsigned window) {
        if (IsSection(window)) {
            return Constant(kNumberWidth, 0);
        }
        if (!features_.symbolic_windows || random_.Chance(50)) {
            return Constant(kNumberWidth, random_.Below(random_.Chance(95) ? 3 : 70));
        }
        auto* const base{random_.Chance(80) ? Number(kNumberWidth, 1) : Resize(Number(8, 1), kNumberWidth)};
        return Remember(
            builder_.CreateAnd(base, Constant(kNumberWidth, random_.Chance(80) ? 1 : 1 + random_.Below(3))));
    }

    void WindowHook() {
        constexpr std::array<llvm::StringRef, 10> kKinds{
            "WindowOpen",
            "WindowOpen",
            "WindowOpen",
            "WindowUse",
            "WindowUse",
            "WindowUse",
            "WindowCover",
            "WindowClose",
            "WindowSet",
            "WindowDrop"};
        const unsigned window{random_.Below(4)};
        const auto kind{random_.From(kKinds)};
        llvm::SmallVector<Value*, 2> arguments{Instance(window)};
        if (kind != "WindowDrop") {
            arguments.push_back(Amount());
        }
        Mark(markers_.ForWindow(kind, window), arguments);
    }

    Value* FieldValue(const FieldShape& field) {
        if (field.is_flag) {
            return random_.Chance(50) ? Constant(1, random_.Below(2)) : Condition(1);
        }
        return random_.Chance(50) ? Constant(kNumberWidth, AnyConstant()) : Number(kNumberWidth, 1);
    }

    void OperationHook() {
        std::vector<OperationShape> fitting;
        for (const auto& operation : Operations()) {
            if (llvm::is_contained(units_, operation.unit)) {
                fitting.push_back(operation);
            }
        }
        const auto& operation{random_.From(fitting)};
        const auto operands{Units()[operation.unit].operands};
        if (random_.Chance(25)) {
            const auto stated{1 + random_.Below((1U << operands.size()) - 1)};
            llvm::SmallVector<Value*, 3> arguments;
            for (const auto [index, field] : llvm::enumerate(operands)) {
                if (((stated >> index) & 1U) != 0) {
                    arguments.push_back(FieldValue(field));
                }
            }
            Mark(
                markers_.Configure(random_.Chance(50) ? "Configure" : "Reconfigure", operation.unit, stated),
                arguments);
            ProgramReported(40);
            return;
        }
        constexpr std::array<llvm::StringRef, 7> kKinds{
            "Init", "Init", "Init", "Execute", "Execute", "Execute", "Uninit"};
        const auto kind{random_.From(kKinds)};
        const auto count{operation.parameters.size() + operands.size()};
        const auto parameters{(1U << operation.parameters.size()) - 1};
        const std::uint32_t stated{random_.Chance(70) ? parameters : random_.Below(std::size_t{1} << count)};
        llvm::SmallVector<Value*, 4> arguments;
        for (unsigned index{0}; index < count; ++index) {
            if (((stated >> index) & 1U) != 0) {
                arguments.push_back(FieldValue(
                    index < operation.parameters.size() ? operation.parameters[index]
                                                        : operands[index - operation.parameters.size()]));
            }
        }
        Mark(markers_.ForOperation(kind, operation, stated), arguments);
        ProgramReported(kind == "Init" ? 60 : 0);
    }

    std::uint32_t ThreadConfigurationWord() { return 0xb2000000U | ((1 + random_.Below(3)) << 16U) | random_.Below(3); }

    void ProgramReported(const unsigned chance) {
        if (features_.unreported_writes && random_.Chance(chance)) {
            Issue(Constant(kNumberWidth, ThreadConfigurationWord()));
        }
    }

    void UnreportedWrite() {
        const auto style{random_.Below(10)};
        const auto word{style < 8 ? ThreadConfigurationWord() : kSetMacroMask};
        Issue(
            style == 7
                ? builder_.CreateSelect(Condition(0), Constant(kNumberWidth, word), Constant(kNumberWidth, kNothing))
                : Constant(kNumberWidth, word));
    }

    void Issue(Value* const word) {
        if (random_.Chance(20)) {
            StoreTo(kInstructionBuffer, word);
            return;
        }
        auto* const type{llvm::FunctionType::get(builder_.getVoidTy(), {builder_.getInt32Ty()}, false)};
        auto* const text{llvm::InlineAsm::get(type, ".ttinsn $0", "r", true)};
        auto* const call{builder_.CreateCall(text, {word})};
        call->setMemoryEffects(llvm::MemoryEffects::inaccessibleMemOnly());
        call->addFnAttr(llvm::Attribute::NoMerge);
    }

    void StoreTo(const std::uint32_t address, Value* const word) {
        auto* const place{llvm::ConstantExpr::getIntToPtr(Constant(kNumberWidth, address), builder_.getPtrTy())};
        builder_.CreateStore(word, place, true);
    }

    unsigned AnyConstantRegister() { return 11 + random_.Below(random_.Chance(60) ? 2 : 4); }

    unsigned AnyDataRegister() { return random_.Below(random_.Chance(75) ? 2 : 8); }

    unsigned AnySource() {
        constexpr unsigned kZero{9};
        const auto style{random_.Below(100)};
        if (style < 40) {
            return AnyDataRegister();
        }
        return style < 80 ? kZero : AnyConstantRegister();
    }

    std::uint32_t WithAddressMode(const std::uint32_t word) {
        constexpr std::uint32_t kLast{3};
        return word | ((random_.Chance(70) ? kLast : random_.Below(4)) << 14U);
    }

    std::uint32_t LoadDataRegister(const unsigned target) {
        constexpr std::array<std::uint32_t, 3> kLoads{0x70000000, 0x70000000, 0x700e0000};
        constexpr std::array<std::uint32_t, 3> kLoadImmediates{0x71000000, 0x71020000, 0x71080000};
        const auto load{random_.Chance(50) ? WithAddressMode(random_.From(kLoads)) : random_.From(kLoadImmediates)};
        return load | (target << 20U);
    }

    std::uint32_t AddressModeWord() {
        constexpr std::uint32_t kFirstUpperMode{23 + 4};
        constexpr std::array<std::uint32_t, 7> kContents{0, 0, 1, 1, 2, 0x2001, 0x1000};
        const auto mode{random_.Chance(40) ? 3U : random_.Below(4)};
        return 0xb2000000U | ((kFirstUpperMode + mode) << 16U) | random_.From(kContents);
    }

    std::uint32_t DataWord() {
        constexpr std::uint32_t kStore{0x72000000};
        constexpr std::uint32_t kMove{0x7c000000};
        constexpr std::uint32_t kMultiplyAdd{0x84000000};
        const auto style{random_.Below(100)};
        if (style < 40) {
            return LoadDataRegister(AnyDataRegister());
        }
        if (style < 60) {
            return WithAddressMode(kStore | (AnyDataRegister() << 20U));
        }
        if (style < 70) {
            return kMove | (AnyDataRegister() << 8U) | (AnyDataRegister() << 4U);
        }
        return (kMultiplyAdd + (random_.Below(3) << 24U)) | (AnySource() << 16U) | (AnySource() << 12U) |
               (AnySource() << 8U) | (AnyDataRegister() << 4U);
    }

    std::uint32_t SfpuWord() {
        if (with_data_registers_ && random_.Chance(50)) {
            return DataWord();
        }
        constexpr std::array<std::uint32_t, 13> kTargets{0, 1, 2, 3, 4, 5, 6, 7, 8, 11, 12, 13, 14};
        constexpr std::uint32_t kLoadMacro{0x93000000};
        constexpr std::uint32_t kConfigure{0x91000000};
        constexpr std::uint32_t kMultiplyAdd{0x84000000};
        constexpr std::uint32_t kMove{0x7c000000};
        constexpr std::uint32_t kStore{0x72000000};
        constexpr std::uint32_t kLoadHalf{0x71080000};
        const std::uint32_t constant{AnyConstantRegister()};
        const auto style{random_.Below(100)};
        if (style < 40) {
            const auto target{random_.Chance(75) ? constant : random_.From(kTargets)};
            return kConfigure | (random_.Below(16) << 8U) | (target << 4U);
        }
        if (style < 65) {
            return (kMultiplyAdd + (random_.Below(3) << 24U)) | (constant << (8U + 4U * random_.Below(3)));
        }
        if (style < 75) {
            return kMove | (constant << 8U);
        }
        if (style < 80) {
            return kMove | (random_.Below(9) << 8U) | 8U;
        }
        if (style < 85) {
            return WithAddressMode(kStore | (constant << 20U));
        }
        if (style < 90) {
            return kMultiplyAdd | (constant << 12U) | ((12 + random_.Below(4)) << 4U);
        }
        if (style < 94) {
            return kLoadHalf | (random_.Below(2) << 17U) | SequenceStep();
        }
        return WithAddressMode(kLoadMacro | (random_.Below(random_.Chance(70) ? 1 : 4) << 22U));
    }

    std::uint32_t SequenceStep() {
        constexpr std::array<std::uint32_t, 8> kSteps{0, 0, 2, 4, 5, 6, 7, 4U | (1U << 3U)};
        return random_.From(kSteps);
    }

    void LoadSequence() {
        constexpr std::uint32_t kConfigure{0x91000000};
        constexpr std::uint32_t kImmediate{1};
        constexpr std::uint32_t kLoadUpperHalf{0x71080000};
        constexpr std::uint32_t kLoadLowerHalf{0x710a0000};
        constexpr std::uint32_t kLoadUnsignedHalf{0x71020000};
        const auto half{SequenceStep() | (SequenceStep() << 8U)};
        const std::uint32_t target{(4 + random_.Below(random_.Chance(70) ? 1 : 4)) << 4U};
        if (random_.Chance(50)) {
            Issue(Constant(kNumberWidth, kConfigure | (half << 8U) | target | kImmediate));
            return;
        }
        Issue(Constant(kNumberWidth, kLoadUnsignedHalf));
        for (const auto load : {kLoadLowerHalf, kLoadUpperHalf}) {
            if (random_.Chance(70)) {
                Issue(Constant(kNumberWidth, load | half));
            }
        }
        if (random_.Chance(30)) {
            Record();
        }
        Issue(Constant(kNumberWidth, kConfigure | target));
    }

    void CopyFirstRegisterTo(const unsigned constant) {
        constexpr std::uint32_t kConfigure{0x91000000};
        constexpr std::uint32_t kRecordOne{0x04000011};
        constexpr std::uint32_t kReplayOne{0x04000010};
        auto* const word{Constant(kNumberWidth, kConfigure | (constant << 4U))};
        const auto style{random_.Below(100)};
        if (style < 10) {
            Issue(builder_.CreateSelect(Condition(0), word, Constant(kNumberWidth, kNothing)));
        } else if (style < 20) {
            Issue(Constant(kNumberWidth, kRecordOne));
            Issue(word);
            Issue(Constant(kNumberWidth, kReplayOne));
        } else {
            Issue(word);
        }
    }

    void LoadConstant(const unsigned constant) {
        constexpr std::uint32_t kConfigureDefault{0x91000001};
        constexpr std::array<std::uint32_t, 5> kLoads{0x71020000, 0x71020000, 0x71020001, 0x71000001, 0x710a0001};
        if (random_.Chance(10)) {
            Issue(Constant(kNumberWidth, kConfigureDefault | (constant << 4U)));
            return;
        }
        Issue(Constant(kNumberWidth, random_.From(kLoads)));
        const auto style{random_.Below(100)};
        if (style < 8) {
            Issue(Constant(kNumberWidth, SfpuWord()));
        } else if (style < 30 && features_.unknown_calls) {
            UnknownCall(kNumberWidth);
        }
        CopyFirstRegisterTo(constant);
    }

    void PassConstantBetweenOperations() {
        constexpr std::uint32_t kMultiplyAdd{0x84009900};
        const auto constant{AnyConstantRegister()};
        for (unsigned step{3 + random_.Below(4)}; step > 0; --step) {
            if (random_.Chance(8)) {
                LoadConstant(constant);
                continue;
            }
            const unsigned owner{1 + random_.Below(2)};
            Mark(markers_.ForScope("OperationEnter", owner));
            for (unsigned access{1 + random_.Below(2)}; access > 0; --access) {
                random_.Chance(60) ? LoadConstant(constant)
                                   : Issue(Constant(kNumberWidth, kMultiplyAdd | (constant << 16U)));
            }
            CloseScope(owner);
        }
    }

    struct SlotRange {
        unsigned first;
        unsigned length;

        [[nodiscard]] std::uint32_t Word(const std::uint32_t mode) const {
            return 0x04000000U | (first << 14U) | (length << 4U) | mode;
        }
    };

    SlotRange AnySlots() {
        const unsigned length{random_.Chance(50) ? 2U : 1 + random_.Below(6)};
        const unsigned first{
            random_.Chance(70) ? kReplayCell * random_.Below(2) : random_.Below(kReplaySlots - length + 1)};
        return {first, length};
    }

    void Record() {
        constexpr std::uint32_t kOnlyRecord{1};
        constexpr std::uint32_t kRecordAndExecute{3};
        const auto slots{AnySlots()};
        Issue(Constant(kNumberWidth, slots.Word(random_.Chance(30) ? kRecordAndExecute : kOnlyRecord)));
        for (unsigned word{0}; word < slots.length; ++word) {
            Issue(Constant(kNumberWidth, random_.Chance(35) ? SfpuWord() : kNothing));
        }
    }

    std::uint32_t TemplateWord() {
        const auto style{random_.Below(100)};
        if (style < 60) {
            return kNothing;
        }
        return style < 85 ? SfpuWord() : AnySlots().Word(0);
    }

    Value* PossiblyUnknownTemplateWord() {
        const auto style{random_.Below(100)};
        if (style < 5) {
            return DeviceValue(kNumberWidth);
        }
        auto* const word{Constant(kNumberWidth, TemplateWord())};
        return style < 10 ? builder_.CreateSelect(Condition(0), word, Constant(kNumberWidth, SfpuWord())) : word;
    }

    void ProgramLoops() {
        has_masked_loop_ = false;
        for (unsigned index{0}; index < kTemplateWords; ++index) {
            StoreTo(
                kMacroOperationTemplate + index * 4,
                index < 2 ? Constant(kNumberWidth, random_.Below(3)) : PossiblyUnknownTemplateWord());
        }
    }

    void ProgramMaskedLoop() {
        constexpr unsigned kSecondWord{1};
        constexpr unsigned kFollowingWords{2};
        constexpr std::array<unsigned, kTemplateWords> kNeeded{
            0, 0, kSecondWord, 0, kFollowingWords, kFollowingWords, kFollowingWords, 0, kSecondWord};
        has_masked_loop_ = true;
        const auto flags{random_.Below(4)};
        for (unsigned index{0}; index < kTemplateWords; ++index) {
            const bool is_used{(kNeeded.at(index) & ~flags) == 0};
            auto* const word{index > 1 && is_used ? PossiblyUnknownTemplateWord() : Constant(kNumberWidth, 0)};
            StoreTo(kMacroOperationTemplate + index * 4, index == 1 ? Constant(kNumberWidth, flags) : word);
        }
    }

    void RunMacroOperation() {
        constexpr std::uint32_t kLoops{0x01800000};
        constexpr std::uint32_t kMasked{0x01000000};
        if (random_.Chance(20)) {
            Issue(Constant(kNumberWidth, kSetMacroMask | random_.Below(4)));
        }
        Issue(Constant(
            kNumberWidth,
            random_.Chance(has_masked_loop_ ? 5 : 60) ? kLoops
                                                      : kMasked | (random_.Below(3) << 16U) | random_.Below(4)));
    }

    void CompiledCode() {
        constexpr llvm::StringLiteral kResult{"vector_result"};
        const bool reads_dst{random_.Chance(50)};
        auto* const result{module_.getOrInsertGlobal(kResult, builder_.getInt32Ty())};
        llvm::SmallVector<llvm::Type*, 2> parameters{builder_.getPtrTy()};
        llvm::SmallVector<Value*, 2> arguments{result};
        if (reads_dst) {
            parameters.push_back(builder_.getInt32Ty());
            arguments.push_back(Constant(kNumberWidth, random_.Chance(60) ? 3 : random_.Below(4)));
        }
        const auto* const name{reads_dst ? "__builtin_rvtt_sfpload" : "__builtin_rvtt_sfpmul"};
        auto* const type{llvm::FunctionType::get(builder_.getVoidTy(), parameters, false)};
        auto* const callee{llvm::cast<llvm::Function>(module_.getOrInsertFunction(name, type).getCallee())};
        const auto returns{llvm::Attribute::getWithStructRetType(module_.getContext(), builder_.getInt32Ty())};
        callee->setDoesNotThrow();
        if (!callee->hasStructRetAttr()) {
            callee->addParamAttr(0, returns);
        }
        builder_.CreateCall(callee, arguments)->addParamAttr(0, returns);
    }

    void RegisterAccess() {
        constexpr unsigned kCompiledShare{6};
        if (with_data_registers_ && random_.Chance(kCompiledShare)) {
            CompiledCode();
            return;
        }
        if (random_.Chance(20)) {
            Issue(Constant(kNumberWidth, AddressModeWord()));
            return;
        }
        const auto style{random_.Below(100)};
        if (style < 38) {
            Issue(Constant(kNumberWidth, SfpuWord()));
        } else if (style < 50) {
            LoadConstant(AnyConstantRegister());
        } else if (style < 57) {
            const auto first{SfpuWord()};
            Issue(
                builder_.CreateSelect(Condition(0), Constant(kNumberWidth, first), Constant(kNumberWidth, SfpuWord())));
        } else if (style < 64) {
            LoadSequence();
        } else if (style < 72) {
            Issue(Constant(kNumberWidth, AnySlots().Word(0)));
        } else if (style < 90) {
            Record();
        } else {
            if (random_.Chance(70)) {
                random_.Chance(25) ? ProgramMaskedLoop() : ProgramLoops();
            }
            RunMacroOperation();
        }
    }

    void SilentZone(const unsigned depth) {
        Mark(markers_.Plain("SilentPush"));
        scopes_.push_back(std::nullopt);
        Statements(depth, 1 + random_.Below(4));
        CloseScope(scopes_.back());
        scopes_.pop_back();
    }

    void CloseScope(const OpenScope scope) {
        Mark(scope ? markers_.ForScope("OperationLeave", *scope) : markers_.Plain("SilentPop"));
    }

    [[nodiscard]] bool IsInOperation() const {
        return llvm::any_of(scopes_, [](const OpenScope scope) { return scope.has_value(); });
    }

    void FunctionOfOperation(const unsigned depth) {
        const unsigned owner{1 + random_.Below(2)};
        Mark(markers_.ForScope("OperationEnter", owner));
        scopes_.emplace_back(owner);
        if (with_data_registers_ && random_.Chance(50)) {
            constexpr std::uint32_t kLoadFirst{0x7000c000};
            Issue(Constant(kNumberWidth, kLoadFirst));
        }
        Statements(depth, 1 + random_.Below(5));
        CloseScope(owner);
        scopes_.pop_back();
    }

    void SplitSilence(const unsigned depth) {
        auto* const condition{Condition(1)};
        const auto guard{[&](const llvm::StringRef kind) {
            auto* const taken{NewBlock()};
            auto* const after{NewBlock()};
            builder_.CreateCondBr(condition, taken, after);
            builder_.SetInsertPoint(taken);
            Mark(markers_.Plain(kind));
            builder_.CreateBr(after);
            builder_.SetInsertPoint(after);
        }};
        guard("SilentPush");
        ++locked_scopes_;
        Statements(depth, 1 + random_.Below(4));
        --locked_scopes_;
        guard("SilentPop");
    }

    BasicBlock* NewBlock() { return BasicBlock::Create(builder_.getContext(), "", &function_); }

    [[nodiscard]] bool IsFinished() { return builder_.GetInsertBlock()->getTerminator() != nullptr; }

    void CloseScopesDownTo(const std::size_t count) {
        for (std::size_t index{scopes_.size()}; index > count; --index) {
            CloseScope(scopes_[index - 1]);
        }
    }

    void Return() {
        CloseScopesDownTo(0);
        builder_.CreateRetVoid();
    }

    Value* NextValue(const llvm::PHINode& phi, const OpenLoop& loop) {
        const unsigned width{phi.getType()->getIntegerBitWidth()};
        if (&phi == loop.phis.front() && random_.Chance(90)) {
            return builder_.CreateAdd(loop.phis.front(), Constant(width, loop.step));
        }
        if (random_.Chance(30)) {
            const auto other{llvm::find_if(loop.phis, [&](const llvm::PHINode* const candidate) {
                return candidate != &phi && candidate->getType() == phi.getType();
            })};
            if (other != loop.phis.end()) {
                return *other;
            }
        }
        return random_.Chance(15) && features_.unknown_calls && features_.windows ? UnknownCall(width)
                                                                                  : Number(width, 2);
    }

    void Repeat(OpenLoop& loop, Value* const condition) {
        std::vector<Value*> next;
        next.reserve(loop.phis.size());
        for (const auto* const phi : loop.phis) {
            next.push_back(NextValue(*phi, loop));
        }
        auto* const from{builder_.GetInsertBlock()};
        for (const auto& [phi, value] : llvm::zip_equal(loop.phis, next)) {
            phi->addIncoming(value, from);
        }
        if (condition == nullptr) {
            builder_.CreateBr(loop.header);
        } else {
            builder_.CreateCondBr(condition, loop.header, loop.exit);
        }
    }

    void Leave() {
        auto& loop{loops_.back()};
        CloseScopesDownTo(loop.scopes);
        const auto style{random_.Below(3)};
        if (style == 0) {
            Repeat(loop, nullptr);
            return;
        }
        loop.leaving.emplace_back(builder_.GetInsertBlock(), Number(kNumberWidth, 0));
        builder_.CreateBr(loop.exit);
    }

    Value* LoopBound(const unsigned width) {
        return random_.Chance(75) ? Constant(width, AnyConstant()) : Number(width, 1);
    }

    Value* StaysInside(const OpenLoop& loop, Value* const counter) {
        constexpr std::array kPredicates{
            llvm::CmpInst::ICMP_ULT,
            llvm::CmpInst::ICMP_ULT,
            llvm::CmpInst::ICMP_NE,
            llvm::CmpInst::ICMP_NE,
            llvm::CmpInst::ICMP_ULE,
            llvm::CmpInst::ICMP_SLT,
            llvm::CmpInst::ICMP_SLE,
            llvm::CmpInst::ICMP_SGT,
            llvm::CmpInst::ICMP_UGT};
        if (random_.Chance(12)) {
            return Condition(1);
        }
        const unsigned width{loop.phis.front()->getType()->getIntegerBitWidth()};
        return Remember(builder_.CreateICmp(random_.From(kPredicates), counter, LoopBound(width)));
    }

    void Loop(const unsigned depth) {
        OpenLoop loop;
        loop.header = NewBlock();
        loop.exit = NewBlock();
        loop.scopes = scopes_.size();
        const unsigned width{AnyWidth()};
        constexpr std::array<unsigned, 8> kSteps{1, 1, 1, 1, 1, 1, ~0U, 2};
        loop.step = random_.From(kSteps);
        const auto start{random_.Chance(70) ? random_.Below(3) : AnyConstant()};
        std::vector<Value*> initial{random_.Chance(85) ? Constant(width, start) : Number(width, 1)};
        for (unsigned extra{random_.Below(3)}; extra > 0; --extra) {
            initial.push_back(NumberOrEntryNumber(AnyWidth()));
        }
        auto* const before{builder_.GetInsertBlock()};
        const std::size_t outside{values_.size()};
        builder_.CreateBr(loop.header);
        builder_.SetInsertPoint(loop.header);
        for (auto* const value : initial) {
            auto* const phi{builder_.CreatePHI(value->getType(), 2)};
            phi->addIncoming(value, before);
            loop.phis.push_back(phi);
            values_.push_back(phi);
        }
        const bool checks_first{random_.Chance(60)};
        std::size_t at_exit{values_.size()};
        if (checks_first) {
            auto* const body{NewBlock()};
            auto* const condition{StaysInside(loop, loop.phis.front())};
            loop.leaving.emplace_back(loop.header, Number(kNumberWidth, 0));
            builder_.CreateCondBr(condition, body, loop.exit);
            at_exit = values_.size();
            builder_.SetInsertPoint(body);
        }
        loops_.push_back(std::move(loop));
        Statements(depth - 1, 1 + random_.Below(5));
        loop = std::move(loops_.back());
        loops_.pop_back();
        if (checks_first) {
            Repeat(loop, nullptr);
        } else {
            auto* const counter{
                random_.Chance(50) ? loop.phis.front()
                                   : Remember(builder_.CreateAdd(loop.phis.front(), Constant(width, loop.step)))};
            auto* const condition{StaysInside(loop, counter)};
            loop.leaving.emplace_back(nullptr, Number(kNumberWidth, 0));
            Repeat(loop, condition);
            loop.leaving.back().first = builder_.GetInsertBlock();
            if (loop.leaving.size() == 1) {
                at_exit = values_.size();
            }
        }
        values_.resize(at_exit);
        builder_.SetInsertPoint(loop.exit);
        if (random_.Chance(40)) {
            auto* const merged{builder_.CreatePHI(Integer(kNumberWidth), 2)};
            for (const auto& [block, value] : loop.leaving) {
                merged->addIncoming(value, block);
            }
            values_.push_back(merged);
        }
        if (random_.Chance(20)) {
            values_.resize(outside);
        }
    }

    void Scan() {
        const unsigned window{random_.Below(4)};
        auto* const instance{IsSection(window) ? Constant(kNumberWidth, 0) : Constant(kNumberWidth, random_.Below(3))};
        auto* const held{random_.Chance(70) ? Constant(kNumberWidth, AnyConstant()) : Number(kNumberWidth, 1)};
        Mark(markers_.ForWindow("WindowOpen", window), {instance, held});
        const unsigned width{AnyWidth()};
        auto* const bound{random_.Chance(60) ? Constant(width, AnyConstant()) : Resize(held, width)};
        const unsigned step{random_.Chance(80) ? 1U : 2U};
        auto* const before{builder_.GetInsertBlock()};
        auto* const header{NewBlock()};
        auto* const body{NewBlock()};
        auto* const after{NewBlock()};
        const bool checks_first{random_.Chance(50)};
        const std::size_t outside{values_.size()};
        builder_.CreateBr(header);
        builder_.SetInsertPoint(header);
        auto* const counter{builder_.CreatePHI(Integer(width), 2)};
        counter->addIncoming(Constant(width, random_.Below(2)), before);
        values_.push_back(counter);
        const auto predicate{random_.Chance(70) ? llvm::CmpInst::ICMP_ULT : llvm::CmpInst::ICMP_NE};
        if (checks_first) {
            builder_.CreateCondBr(builder_.CreateICmp(predicate, counter, bound), body, after);
        } else {
            builder_.CreateBr(body);
        }
        builder_.SetInsertPoint(body);
        if (random_.Chance(20)) {
            Statements(0, 1);
        }
        const auto offset{random_.Chance(70) ? 0U : random_.Below(3)};
        auto* const item{builder_.CreateAdd(Resize(counter, kNumberWidth), Constant(kNumberWidth, offset))};
        Mark(markers_.ForWindow(random_.Chance(60) ? "WindowUse" : "WindowCover", window), {instance, item});
        auto* const next{builder_.CreateAdd(counter, Constant(width, step))};
        counter->addIncoming(next, builder_.GetInsertBlock());
        if (checks_first) {
            builder_.CreateBr(header);
        } else {
            builder_.CreateCondBr(builder_.CreateICmp(predicate, next, bound), header, after);
        }
        values_.resize(outside);
        builder_.SetInsertPoint(after);
    }

    struct Arm {
        BasicBlock* end;
        Value* value;
    };

    void Merge(const std::vector<Arm>& arms, BasicBlock* const after) {
        for (const auto& arm : arms) {
            llvm::BranchInst::Create(after, arm.end);
        }
        builder_.SetInsertPoint(after);
        if (arms.size() > 1 && random_.Chance(70)) {
            auto* const merged{builder_.CreatePHI(arms.front().value->getType(), 2)};
            for (const auto& arm : arms) {
                merged->addIncoming(arm.value, arm.end);
            }
            values_.push_back(merged);
        }
    }

    void Branch(const unsigned depth) {
        const unsigned width{AnyWidth()};
        auto* const condition{Condition(1)};
        auto* const taken{NewBlock()};
        auto* const skipped{NewBlock()};
        auto* const after{NewBlock()};
        builder_.CreateCondBr(condition, taken, skipped);
        std::vector<Arm> arms;
        const std::size_t common{values_.size()};
        builder_.SetInsertPoint(taken);
        const auto escape{random_.Below(100)};
        Statements(depth, random_.Below(3));
        if (locked_scopes_ == 0 && escape < 15) {
            Return();
        } else if (locked_scopes_ == 0 && escape < 35 && !loops_.empty()) {
            Leave();
        } else {
            arms.push_back({nullptr, NumberOrEntryNumber(width)});
            arms.back().end = builder_.GetInsertBlock();
        }
        values_.resize(common);
        builder_.SetInsertPoint(skipped);
        if (random_.Chance(50)) {
            Statements(depth, 1 + random_.Below(2));
        }
        arms.push_back({nullptr, NumberOrEntryNumber(width)});
        arms.back().end = builder_.GetInsertBlock();
        values_.resize(common);
        Merge(arms, after);
    }

    void Switch(const unsigned depth) {
        const unsigned width{features_.wide && random_.Chance(60) ? 64 : AnyWidth()};
        const unsigned result{AnyWidth()};
        auto* const selector{Number(width, 1)};
        auto* const other{NewBlock()};
        auto* const after{NewBlock()};
        auto* const choice{builder_.CreateSwitch(selector, other)};
        std::vector<Arm> arms;
        const std::size_t common{values_.size()};
        llvm::SmallPtrSet<llvm::ConstantInt*, 4> used;
        BasicBlock* target{nullptr};
        for (unsigned option{2 + random_.Below(3)}; option > 0; --option) {
            auto number{AnyConstant()};
            if (width == 64 && random_.Chance(40)) {
                number += std::uint64_t{1} << kNumberWidth;
            }
            auto* const value{Constant(width, number)};
            if (!used.insert(value).second) {
                continue;
            }
            if (target != nullptr && random_.Chance(25)) {
                choice->addCase(value, target);
                continue;
            }
            target = NewBlock();
            choice->addCase(value, target);
            builder_.SetInsertPoint(target);
            Statements(depth, random_.Below(3));
            arms.push_back({nullptr, Number(result, 1)});
            arms.back().end = builder_.GetInsertBlock();
            values_.resize(common);
        }
        builder_.SetInsertPoint(other);
        Statements(depth, random_.Below(2));
        arms.push_back({nullptr, Number(result, 1)});
        arms.back().end = builder_.GetInsertBlock();
        values_.resize(common);
        Merge(arms, after);
    }

    void Statement(const unsigned depth) {
        const auto style{random_.Below(100)};
        if (depth != 0) {
            if (style < 12) {
                Branch(depth - 1);
                return;
            }
            if (style < 22 && features_.loops) {
                Loop(depth);
                return;
            }
            if (style < 24 && features_.loops && features_.windows) {
                Scan();
                return;
            }
            if (style < 27 && features_.switches) {
                Switch(depth - 1);
                return;
            }
            if (style < 31 && features_.silence) {
                SilentZone(depth - 1);
                return;
            }
            if (style < 34 && features_.split_silence) {
                SplitSilence(depth - 1);
                return;
            }
            if (style < 55 && features_.registers) {
                !IsInOperation() && random_.Chance(30) ? PassConstantBetweenOperations()
                                                       : FunctionOfOperation(depth - 1);
                return;
            }
        }
        if (style < 42 && features_.remarks) {
            Mark(markers_.Plain(random_.Chance(50) ? "Unsupported" : "WindowUnstated"));
        } else if (style < 45 && features_.unknown_calls) {
            UnknownCall(random_.Chance(70) ? kNumberWidth : AnyWidth());
        } else if (style < 48) {
            Number(AnyWidth(), 2);
        } else {
            Hook();
        }
    }

    void Hook() {
        llvm::SmallVector<void (Generator::*)(), 4> hooks;
        if (features_.windows) {
            hooks.push_back(&Generator::WindowHook);
        }
        if (features_.operations) {
            hooks.push_back(&Generator::OperationHook);
        }
        if (features_.assertions) {
            hooks.push_back(&Generator::AssertionHook);
        }
        if (features_.unreported_writes) {
            hooks.push_back(&Generator::UnreportedWrite);
        }
        if (features_.registers && random_.Chance(IsInOperation() ? 75 : 20)) {
            hooks.assign({&Generator::RegisterAccess});
        }
        if (!hooks.empty()) {
            (this->*random_.From(hooks))();
        }
    }

    void AssertionHook() { Mark(markers_.Assertion(), {Condition(2)}); }

    void Statements(const unsigned depth, const unsigned count) {
        for (unsigned index{0}; index < count && budget_ > 0; ++index) {
            --budget_;
            Statement(depth);
        }
    }

    void ChooseConstants() {
        constexpr std::array<std::uint64_t, 12> kExtreme{
            127, 128, 255, 256, 300, 65535, 65536, 0x7fffffff, 0x80000000, 0xffffffff, 0x100000000, 0x100000002};
        for (unsigned count{2 + random_.Below(3)}; count > 0; --count) {
            constants_.push_back(random_.Below(random_.Chance(70) ? 5 : 10));
        }
        if (features_.extreme_numbers) {
            constants_.push_back(random_.From(kExtreme));
        }
    }

    void DeclareGlobals() {
        device_ = new llvm::GlobalVariable{
            module_, Integer(64), false, llvm::GlobalValue::ExternalLinkage, nullptr, "device"};
        table_width_ = features_.narrow && random_.Chance(40) ? 8 : kNumberWidth;
        table_size_ = random_.Chance(50) ? 2 : 4;
        llvm::SmallVector<llvm::Constant*, 4> entries;
        const bool is_uniform{random_.Chance(20)};
        for (unsigned index{0}; index < table_size_; ++index) {
            entries.push_back(is_uniform && index != 0 ? entries.front() : Constant(table_width_, AnyConstant()));
        }
        auto* const type{llvm::ArrayType::get(Integer(table_width_), table_size_)};
        table_ = new llvm::GlobalVariable{
            module_, type, true, llvm::GlobalValue::InternalLinkage, llvm::ConstantArray::get(type, entries), "table"};
    }

public:
    Generator(llvm::Function& function, const std::uint64_t seed, const bool with_data_registers) :
        random_(seed),
        features_(ChooseFeatures(random_)),
        with_data_registers_(with_data_registers),
        module_(*function.getParent()),
        function_(function),
        markers_(module_),
        builder_(BasicBlock::Create(module_.getContext(), "", &function)) {}

    void Run() {
        constexpr std::array<std::array<unsigned, 2>, 3> kThreads{{{0, 0}, {1, 2}, {3, 3}}};
        for (const auto unit : random_.From(kThreads)) {
            if (!llvm::is_contained(units_, unit)) {
                units_.push_back(unit);
            }
        }
        ChooseConstants();
        DeclareGlobals();
        if (random_.Chance(90)) {
            Mark(markers_.ThreadInit(units_));
        }
        for (unsigned count{random_.Below(3)}; count > 0; --count) {
            DeviceValue(AnyWidth());
        }
        for (auto& argument : function_.args()) {
            values_.push_back(&argument);
        }
        for (const auto unit : units_) {
            if (features_.operations && random_.Chance(75)) {
                const auto operands{Units()[unit].operands};
                std::vector<Value*> stated;
                for (const auto& operand : operands) {
                    stated.push_back(Constant(operand.is_flag ? 1 : kNumberWidth, 1));
                }
                Mark(markers_.Configure("Configure", unit, (1U << operands.size()) - 1), stated);
            }
        }
        budget_ = 4 + static_cast<int>(random_.Below(30));
        while (budget_ > 0) {
            Statements(3, 1);
        }
        Return();
        DescribeScopes(function_);
    }

    SolverSettings ChooseSettings() {
        constexpr std::array<std::size_t, 8> kLimits{64, 64, 64, 1, 2, 3, 4, 8};
        SolverSettings settings;
        settings.partition_limit = random_.From(kLimits);
        settings.is_path_sensitive = !random_.Chance(15);
        return settings;
    }

    std::string ChoosePasses() {
        constexpr std::array<llvm::StringRef, 14> kPasses{
            "instcombine<no-verify-fixpoint>",
            "simplifycfg",
            "gvn",
            "jump-threading",
            "loop(loop-rotate)",
            "loop(indvars)",
            "loop-mssa(licm)",
            "early-cse",
            "sccp",
            "reassociate",
            "sink",
            "correlated-propagation",
            "loop-mssa(simple-loop-unswitch<nontrivial>)",
            "tailcallelim"};
        const auto style{random_.Below(100)};
        if (style < 45) {
            return {};
        }
        if (style < 65) {
            return "default<O1>";
        }
        std::string passes;
        for (unsigned count{1 + random_.Below(4)}; count > 0; --count) {
            passes += (passes.empty() ? "" : ",") + random_.From(kPasses).str();
        }
        return "function(" + passes + ")";
    }
};

void Optimize(llvm::Module& module, const llvm::StringRef passes) {
    llvm::LoopAnalysisManager loop_analyses;
    llvm::FunctionAnalysisManager function_analyses;
    llvm::CGSCCAnalysisManager component_analyses;
    llvm::ModuleAnalysisManager module_analyses;
    llvm::PipelineTuningOptions tuning;
    tuning.LoopVectorization = false;
    tuning.SLPVectorization = false;
    tuning.LoopUnrolling = false;
    llvm::PassBuilder builder{nullptr, tuning};
    builder.registerModuleAnalyses(module_analyses);
    builder.registerCGSCCAnalyses(component_analyses);
    builder.registerFunctionAnalyses(function_analyses);
    builder.registerLoopAnalyses(loop_analyses);
    builder.crossRegisterProxies(loop_analyses, function_analyses, component_analyses, module_analyses);
    llvm::ModulePassManager manager;
    llvm::cantFail(builder.parsePassPipeline(manager, passes));
    manager.run(module, module_analyses);
}

}  // namespace

GeneratedCase Generate(const std::uint64_t seed, const bool with_data_registers) {
    GeneratedCase result;
    result.context = std::make_unique<llvm::LLVMContext>();
    result.module = std::make_unique<llvm::Module>("generated", *result.context);
    result.module->setDataLayout("e-m:e-p:32:32-i64:64-n32-S128");
    result.module->setTargetTriple("riscv32-unknown-elf");
    auto* const number{llvm::Type::getInt32Ty(*result.context)};
    auto* const type{llvm::FunctionType::get(llvm::Type::getVoidTy(*result.context), {number, number}, false)};
    result.function = llvm::Function::Create(type, llvm::GlobalValue::ExternalLinkage, "kernel", *result.module);
    result.function->setDoesNotThrow();
    Generator generator{*result.function, seed, with_data_registers};
    generator.Run();
    result.solver = generator.ChooseSettings();
    result.passes = generator.ChoosePasses();
    if (llvm::verifyModule(*result.module, &llvm::errs())) {
        llvm::report_fatal_error("the generator produced an invalid module");
    }
    if (!result.passes.empty()) {
        Optimize(*result.module, result.passes);
    }
    return result;
}

}  // namespace tt::lint::soundness
